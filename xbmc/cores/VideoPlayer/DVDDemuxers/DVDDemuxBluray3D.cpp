/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDDemuxBluray3D.h"

#include "DVDDemuxFFmpeg.h"
#include "DVDDemuxUtils.h"
#include "DVDInputStreams/DVDInputStreamBluray.h"
#include "DVDInputStreams/DVDInputStreamBlurayFile.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/MultiviewChoice.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <mutex>

extern "C"
{
#include <libavcodec/avcodec.h>
}

namespace
{
// Two access units belong together when their timestamps agree to within this much. Well
// below a frame interval, so neighbouring frames can never be confused, but loose enough
// to absorb rounding between the two demuxers.
constexpr double PTS_MATCH_TOLERANCE = DVD_MSEC_TO_TIME(10);

// After a seek the dependent view is placed this far before where it is wanted, so that it
// is always behind the base view and the matching loop can catch it up. Landing it too late
// would leave it permanently ahead, and the title would silently play in 2D.
constexpr double SEEK_BACK_OFF_MS = 3000.0;

// Largest gap the dependent view is allowed to skip forward over to reach the base view.
// A real gap is a few frames; anything beyond this is a bad timestamp rather than a stream
// position, and chasing it would run the dependent view to its end and leave the title in
// 2D for good. CDVDDemuxFFmpeg::ConvertTimestamp() produces exactly that on the first
// packet of a clip, which it hands over without subtracting the stream start time.
constexpr double MAX_CATCH_UP = DVD_MSEC_TO_TIME(10000);

// Base view access units allowed to go by unpaired before the dependent view is placed
// against the base view again. Bridging a clip change takes one or two; a run this long
// means the two are not going to meet on their own.
constexpr int MAX_UNMERGED = 12;

// How long, in base view time, to leave the dependent view alone after placing it again for
// want of a pair. Each placing costs a seek and a re-read of the clip.
constexpr double REALIGN_INTERVAL = DVD_SEC_TO_TIME(5);

/*!
 * \brief Length of a leading Annex-B access unit delimiter, or 0 if there is not one.
 *
 * Each view arrives as its own access unit, so the dependent view carries a delimiter of
 * its own. Left in place it would sit in the middle of the merged access unit and read as
 * the start of a new one.
 */
size_t LeadingAccessUnitDelimiter(const uint8_t* data, size_t size)
{
  size_t start{0};
  if (size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1)
    start = 4;
  else if (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1)
    start = 3;
  else
    return 0;

  // nal_unit_type 9 is the access unit delimiter
  if (start >= size || (data[start] & 0x1f) != 9)
    return 0;

  // Skip to the next start code, which is where the payload proper begins.
  for (size_t i = start + 1; i + 3 <= size; ++i)
  {
    if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
      return (i > 0 && data[i - 1] == 0) ? i - 1 : i;
  }

  return 0;
}
} // namespace

CDVDDemuxBluray3D::CDVDDemuxBluray3D() = default;

CDVDDemuxBluray3D::~CDVDDemuxBluray3D()
{
  // Hades: as every clip is left, so that the log has what became of the last one too
  CloseDependentView();
}

bool CDVDDemuxBluray3D::Open(const std::shared_ptr<CDVDInputStream>& input)
{
  m_bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(input);
  if (!m_bluray)
    return false;

  // An ffmpeg without H.264 MVC support would ignore the appended dependent view and
  // decode the base view alone - after the multiview flag has already cost the stream
  // its hardware decoder. Leave the title to the ordinary 2D path instead.
  if (!avcodec_find_decoder_by_name(KODI::MULTIVIEW::DECODER_NAME))
  {
    CLog::LogF(LOGDEBUG, "no MVC decoder, playing the base view only");
    return false;
  }

  // Hades: from here on the input is read (HasReadInput())
  m_inputRead = true;

  m_base = std::make_unique<CDVDDemuxFFmpeg>();
  // Hades: the dependent view is matched to the base view on the timeline of the clip
  // (CalculatePtsOffset()), so the base view stays on it, not on the playlist's
  m_base->SetBlurayTitleTime(false);
  if (!m_base->Open(input, false))
  {
    m_base.reset();
    return false;
  }

  // Hades: a disc may start on something without a picture. This demuxer then hands on what
  // the base demuxer reads, untouched, until a stream change brings a video stream. Giving the
  // disc back to the plain demuxer here would have it opened a second time, from wherever this
  // one left it.
  FindBaseVideoStream();

  // A 3D disc plays plenty that is not 3D - idents, warnings, a menu - and in navigation
  // mode which of those is next is not known until libbluray has been read far enough to
  // choose it, which is what opening the base view above just did. So the dependent view
  // is looked for now and again whenever the streams change, and its absence is an
  // ordinary state rather than a reason to give up on the title.
  OpenDependentView();

  return true;
}

bool CDVDDemuxBluray3D::FindBaseVideoStream()
{
  m_baseVideoStreamId = -1;

  for (const CDemuxStream* stream : m_base->GetStreams())
  {
    if (stream && stream->type == StreamType::VIDEO)
    {
      m_baseVideoStreamId = stream->uniqueId;
      if (stream->dvdNavId == HDMV_PID_VIDEO)
        break;
    }
  }

  // (Hades: an ordinary state, see Open())
  if (m_baseVideoStreamId < 0)
    CLog::LogF(LOGDEBUG, "no video stream in the base view");

  return m_baseVideoStreamId >= 0;
}

bool CDVDDemuxBluray3D::OpenDependentView()
{
  CloseDependentView();

  // (Hades: nor without a video stream to append it to)
  if (m_aborted || m_baseVideoStreamId < 0)
    return false;

  unsigned int clip{0};
  std::string codec;
  std::chrono::milliseconds inTime{0};
  unsigned int playItem{0};
  bool baseViewIsRightEye{false};
  const char* why{nullptr};
  if (!m_bluray->GetStereoscopicClip(clip, codec, inTime, playItem, baseViewIsRightEye, why))
    return false;

  // Hades: the eye of the base view is the one of the playlist that named the clip
  m_playItem = playItem;
  m_baseViewIsRightEye = baseViewIsRightEye;

  // A clip that will not open is not going to open on the next access unit either, and
  // finding that out again costs a read of it and a probe. Some of a 3D disc's play items
  // name a dependent view that holds nothing decodable - a menu's, on one retail disc -
  // and those play for as long as the viewer is in the menu, so remember it.
  m_unopenableClip = static_cast<int>(clip);

  m_dependentInput = m_bluray->OpenClipStream(clip, codec);
  if (!m_dependentInput)
  {
    LogNoSecondView(clip, "the clip could not be opened");
    return false;
  }

  m_dependentClip = static_cast<int>(clip);

  {
    std::unique_lock lock(m_dependentSection);
    m_dependent = std::make_unique<CDVDDemuxFFmpeg>();
  }

  if (!m_dependent->Open(m_dependentInput, false))
  {
    CLog::LogF(LOGERROR, "could not demux the dependent view clip");
    LogNoSecondView(clip, "the clip could not be demuxed");
    CloseDependentView();
    return false;
  }

  for (const CDemuxStream* stream : m_dependent->GetStreams())
  {
    if (stream && stream->type == StreamType::VIDEO)
    {
      m_dependentVideoStreamId = stream->uniqueId;
      if (stream->dvdNavId == HDMV_PID_VIDEO_SS)
        break;
    }
  }

  if (m_dependentVideoStreamId < 0)
  {
    CLog::LogF(LOGERROR, "no video stream in the dependent view clip");
    LogNoSecondView(clip, "the clip has no video stream");
    CloseDependentView();
    return false;
  }

  // Hades: without the mark the stream is not decoded as two views, and nothing is appended
  // to it; the clip is not tried again for this play item.
  if (!MarkBaseViewStereoscopic())
  {
    LogNoSecondView(clip, "the base view is not a stream that can be marked as two views");
    CloseDependentView();
    return false;
  }

  m_unopenableClip = -1;

  CalculatePtsOffset();
  CalculateFrameDuration();

  CLog::Log(LOGINFO,
            "CDVDDemuxBluray3D - the second view of play item {} is read from clip {:05}, {} ms "
            "from the base view",
            m_playItem, clip, static_cast<int64_t>(DVD_TIME_TO_MSEC(m_ptsOffset)));

  // The clip starts at its beginning and the play item need not, so place the dependent view
  // where the play item does. The base view cannot be asked where that is: libbluray reaches
  // the next play item while the base view access units of the one before it are still coming
  // out of the demuxer, so the next base view timestamp may still belong to the play item
  // being left - and where each clip restarts its timestamps, seeking to it lands the new clip
  // past its own end. A resync already pending is a seek, which does need a base view
  // timestamp: the play item it lands in need not be entered at its in time.
  if (!m_resyncPending)
    SeekDependent(inTime);

  return true;
}

void CDVDDemuxBluray3D::LogNoSecondView(unsigned int clip, const char* why)
{
  CLog::Log(LOGINFO,
            "CDVDDemuxBluray3D - the second view of play item {} (clip {:05}) is not read ({}): "
            "its base view plays alone",
            m_playItem, clip, why);
}

void CDVDDemuxBluray3D::CloseDependentView()
{
  // Hades: one line for what became of the clip
  if (m_dependentClip >= 0 && (m_pairedInClip || m_aloneInClip))
    CLog::Log(LOGINFO,
              "CDVDDemuxBluray3D - clip {:05} is left: {} pictures went on with their second "
              "view, {} with the base view alone",
              m_dependentClip, m_pairedInClip, m_aloneInClip);
  m_pairedInClip = 0;
  m_aloneInClip = 0;
  m_loggedReads = false;
  m_placedWithoutPair = 0;
  m_placingGivenUp = false;
  m_loggedEnded = false;
  // (Hades: m_rejoin stays. It is about what the decoder got, which another clip, another
  // angle or a playlist that is read again do not change: see Read().)

  if (m_pendingDependent)
  {
    CDVDDemuxUtils::FreeDemuxPacket(m_pendingDependent);
    m_pendingDependent = nullptr;
  }

  // The offsets describe the play item being left behind.
  m_bluray->GetOffsetMetadata()->Flush();

  {
    std::unique_lock lock(m_dependentSection);
    m_dependent.reset();
  }

  m_dependentInput.reset();
  m_dependentVideoStreamId = -1;
  m_dependentClip = -1;
  m_dependentEnded = false;
  m_ptsOffset = 0.0;
  m_unmergedBase = 0;
  m_lastRealignPts = DVD_NOPTS_VALUE;
}

bool CDVDDemuxBluray3D::MarkBaseViewStereoscopic()
{
  auto* stream{dynamic_cast<CDemuxStreamVideo*>(m_base->GetStream(m_baseVideoStreamId))};
  if (!stream)
    return false;

  // Hades: the stream is marked as this tree marks a stream of two views (KODI::MULTIVIEW, as
  // CDVDDemuxFFmpeg does for a Matroska file). It is announced as what the decoder of both
  // views gives, one picture with the left eye on the left, and the mark says which eye the
  // base view is: the left one unless the playlist says that the eyes are swapped. Only an
  // H.264 stream has such a decoder.
  if (stream->codec != AV_CODEC_ID_H264)
    return false;

  if (stream->multiview && stream->multiviewBaseRight == m_baseViewIsRightEye &&
      stream->stereo_mode == KODI::MULTIVIEW::PACKED_STEREO_MODE)
    return true;

  stream->stereo_mode = KODI::MULTIVIEW::PACKED_STEREO_MODE;
  stream->multiview = true;
  stream->multiviewBaseRight = m_baseViewIsRightEye;
  // A mark that is new on a stream that plays already is counted as a change of the stream.
  // The player then compares, at the next packet of the stream, what it knows of it, and where
  // that differs it opens its streams again (CVideoPlayer::CheckStreamChanges()), with the
  // decoder of both views for this one. It does not while the navigation of a disc has chosen
  // an audio or a subtitle stream (OpenDefaultStreams() returns before it opens anything): the
  // decoder that plays then stays, takes the packets with both views in them, and plays their
  // base view. A stream that is opened anew (another title, a new demuxer) is opened by its
  // mark in any case.
  ++stream->changes;

  // (what this demuxer did; which decoder takes the stream is said where one is opened)
  CLog::Log(LOGINFO,
            "CDVDDemuxBluray3D - stream {} is marked as a stream of two views, its base view "
            "the {} eye (by the playlist); the second view is appended to its packets",
            stream->uniqueId, m_baseViewIsRightEye ? "right" : "left");
  return true;
}

void CDVDDemuxBluray3D::CalculateFrameDuration()
{
  m_frameDuration = 0.0;

  const auto* stream{
      dynamic_cast<const CDemuxStreamVideo*>(m_base->GetStream(m_baseVideoStreamId))};
  if (stream && stream->iFpsRate > 0 && stream->iFpsScale > 0)
    m_frameDuration = DVD_TIME_BASE * static_cast<double>(stream->iFpsScale) / stream->iFpsRate;
}

void CDVDDemuxBluray3D::ReadOffsetMetadata(const DemuxPacket& dependent, double pts)
{
  if (m_frameDuration <= 0.0 || pts == DVD_NOPTS_VALUE)
    return;

  // Hades: enough access units to cover a couple of GOPs before saying the title has none
  constexpr unsigned int ACCESS_UNITS_BEFORE_GIVING_UP{120};

  KODI::VIDEO::BLURAY::OffsetMetadata metadata;
  if (!KODI::VIDEO::BLURAY::ParseOffsetMetadata(dependent.pData, dependent.iSize, metadata))
  {
    m_bluray->GetOffsetMetadata()->NoteFrame(pts);

    if (!m_loggedOffsetMetadata && !m_loggedOffsetMetadataMissing &&
        ++m_offsetAccessUnitsWithout == ACCESS_UNITS_BEFORE_GIVING_UP)
    {
      m_loggedOffsetMetadataMissing = true;
      CLog::Log(LOGINFO,
                "CDVDDemuxBluray3D - no plane offsets in the first {} access units of the "
                "dependent view: the depth setting places the subtitles",
                m_offsetAccessUnitsWithout);
    }
    return;
  }

  // Hades: without debug logging, as the subtitles' depth depends on it
  if (!m_loggedOffsetMetadata)
  {
    m_loggedOffsetMetadata = true;
    CLog::Log(LOGINFO,
              "CDVDDemuxBluray3D - the dependent view carries plane offsets: {} sequence(s), {} "
              "frame(s) in the first GOP",
              metadata.sequences, metadata.frames);
  }

  m_bluray->GetOffsetMetadata()->Add(pts, m_frameDuration, std::move(metadata));
}

void CDVDDemuxBluray3D::CalculatePtsOffset()
{
  // Both clips give the same access unit the same timestamp, but each demuxer rebases on
  // the start time of its own stream before handing the packet over. Work out the constant
  // difference between the two, rather than trying to observe it, because after a seek
  // there is no known good pair to measure it from.
  //
  // This mirrors what CDVDDemuxFFmpeg::ConvertTimestamp() subtracts. The transport stream
  // branch there cannot apply to either of these: the base view is a Blu-ray, and the
  // dependent view is opened unparsed, both of which are excluded from it.
  double baseStart{0.0};
  if (m_bluray->GetSupportedMenuType() != MenuType::NATIVE && m_base->m_pFormatContext &&
      m_base->m_pFormatContext->start_time != static_cast<int64_t>(AV_NOPTS_VALUE))
  {
    baseStart = static_cast<double>(m_base->m_pFormatContext->start_time) / AV_TIME_BASE;
  }

  double dependentStart{0.0};
  if (m_dependent->m_pFormatContext &&
      m_dependent->m_pFormatContext->start_time != static_cast<int64_t>(AV_NOPTS_VALUE))
  {
    dependentStart = static_cast<double>(m_dependent->m_pFormatContext->start_time) / AV_TIME_BASE;
  }

  m_ptsOffset = (dependentStart - baseStart) * DVD_TIME_BASE;

  CLog::Log(LOGDEBUG, "CDVDDemuxBluray3D - dependent view timestamps offset by {}ms",
            DVD_TIME_TO_MSEC(m_ptsOffset));
}

DemuxPacket* CDVDDemuxBluray3D::ReadDependent()
{
  if (!m_dependent || m_dependentEnded)
    return nullptr;

  // Skip anything that is not the dependent view itself. The clip should hold nothing
  // else, but it costs little to be sure.
  while (true)
  {
    // Hades: what is read of the second view for one picture of the base view has an end
    // (KODI::MULTIVIEW::DISC_READS_PER_PICTURE). The picture then goes on alone.
    if (m_readsLeft == 0)
    {
      if (!m_loggedReads)
      {
        m_loggedReads = true;
        CLog::Log(LOGINFO,
                  "CDVDDemuxBluray3D - clip {:05}: the clip of the second view was read {} times "
                  "for one picture of the base view without reaching it; that picture goes on "
                  "alone",
                  m_dependentClip, KODI::MULTIVIEW::DISC_READS_PER_PICTURE);
      }
      return nullptr;
    }
    --m_readsLeft;

    DemuxPacket* packet{m_dependent->Read()};
    if (!packet)
    {
      m_dependentEnded = true;
      return nullptr;
    }

    if (packet->iStreamId == m_dependentVideoStreamId && packet->iSize > 0)
    {
      if (packet->pts != DVD_NOPTS_VALUE)
        return packet;

      // Without a timestamp an access unit cannot be paired with anything. The one way to
      // get here is the demuxer having split an access unit larger than its packet limit,
      // which the limit set for this stream is meant to rule out, so say so if it happens.
      if (!m_loggedUntimedDependent)
      {
        m_loggedUntimedDependent = true;
        CLog::LogF(LOGWARNING, "dropping a dependent view access unit without a timestamp ({} "
                               "bytes) - a split access unit?",
                   packet->iSize);
      }
    }

    CDVDDemuxUtils::FreeDemuxPacket(packet);
  }
}

DemuxPacket* CDVDDemuxBluray3D::MergeViews(DemuxPacket* base, DemuxPacket* dependent)
{
  const size_t skip{LeadingAccessUnitDelimiter(dependent->pData, dependent->iSize)};

  // Grown in place, so that every other field of the base view packet goes through as it
  // is - including any DemuxPacket gains later.
  if (!CDVDDemuxUtils::AppendData(base, dependent->pData + skip,
                                  static_cast<int>(dependent->iSize - skip)))
    CLog::LogF(LOGERROR, "could not append the dependent view to the base view access unit");

  CDVDDemuxUtils::FreeDemuxPacket(dependent);

  return base;
}

DemuxPacket* CDVDDemuxBluray3D::WentAlone(DemuxPacket* base)
{
  // Hades: a picture that goes on alone leaves the decoder without what the second view of
  // the next ones is predicted from. Nothing is appended from here on until an anchor picture
  // (KODI::MULTIVIEW::Rejoin, in Append()), whether or not a picture went on with its second
  // view before this one.
  KODI::MULTIVIEW::WentAlone(m_rejoin);
  ++m_aloneInClip;
  return base;
}

DemuxPacket* CDVDDemuxBluray3D::Append(DemuxPacket* base, DemuxPacket* dependent)
{
  // Hades: nothing is appended to a stream that is not marked as two views. The mark is asked
  // for before every packet that is put together (it costs a look at the stream once it is
  // there): a stream list that was rebuilt without this demuxer hearing of it is marked here.
  if (!MarkBaseViewStereoscopic())
  {
    CDVDDemuxUtils::FreeDemuxPacket(dependent);
    const int clip{m_dependentClip};
    LogNoSecondView(static_cast<unsigned int>(clip),
                    "the base view is no longer a stream that can be marked as two views");
    CloseDependentView();
    m_unopenableClip = clip;
    // (this picture went on alone)
    KODI::MULTIVIEW::WentAlone(m_rejoin);
    return base;
  }

  // Hades: the plane offsets of the pair, whether or not the second view is appended below
  // (they place the subtitles, whatever the decoder gets)
  ReadOffsetMetadata(*dependent, base->pts);

  // Hades: after pictures that went on alone, not before an anchor picture of the second
  // view, and nothing that is shown before that anchor
  const bool anchor{KODI::MULTIVIEW::IsAnchorOfSecondView(
      dependent->pData, static_cast<size_t>(dependent->iSize))};
  const unsigned int alone{m_rejoin.alone};
  const unsigned int dropped{m_rejoin.dropped};
  switch (KODI::MULTIVIEW::Offer(m_rejoin, anchor, static_cast<int64_t>(base->pts)))
  {
    case KODI::MULTIVIEW::Join::ALONE:
      CDVDDemuxUtils::FreeDemuxPacket(dependent);
      ++m_aloneInClip;
      return base;
    case KODI::MULTIVIEW::Join::APPEND_AT_ANCHOR:
      CLog::Log(LOGINFO,
                "CDVDDemuxBluray3D - clip {:05}: the second view is back, from an anchor picture "
                "at {} ms on, after {} pictures of the base view alone (what is shown before "
                "that picture still goes on alone)",
                m_dependentClip, static_cast<int64_t>(DVD_TIME_TO_MSEC(base->pts)), alone);
      break;
    case KODI::MULTIVIEW::Join::APPEND_UNANCHORED:
      CLog::Log(LOGINFO,
                "CDVDDemuxBluray3D - clip {:05}: the second view is back at {} ms without an "
                "anchor picture: {} access units of it were at hand since a picture went on "
                "alone and none of them was an anchor, so it is appended as it comes ({} "
                "pictures of the base view went on alone)",
                m_dependentClip, static_cast<int64_t>(DVD_TIME_TO_MSEC(base->pts)), dropped,
                alone);
      break;
    case KODI::MULTIVIEW::Join::APPEND:
      break;
  }

  const int size{base->iSize};
  MergeViews(base, dependent);
  // (there was no memory for it, and MergeViews() said so)
  if (base->iSize == size)
    return WentAlone(base);

  // Hades: one line when the pairing starts
  if (m_pairedInClip++ == 0)
    CLog::Log(LOGINFO,
              "CDVDDemuxBluray3D - clip {:05}: the second view is paired with the base view, "
              "from {} ms on",
              m_dependentClip, static_cast<int64_t>(DVD_TIME_TO_MSEC(base->pts)));

  return base;
}

DemuxPacket* CDVDDemuxBluray3D::Read()
{
  if (!m_base)
    return nullptr;

  DemuxPacket* packet{m_base->Read()};
  if (!packet)
    return nullptr;

  if (packet->iStreamId == DMX_SPECIALID_STREAMCHANGE)
  {
    // The stream list was rebuilt, so find the base view in it again and put the multiview
    // flag back if the play item still has a second eye. The play item may have changed as
    // well, and CheckDependentView() reopens the clip only if it has.
    FindBaseVideoStream();
    CheckDependentView();
    // (Hades: a stream that cannot be marked gets nothing appended)
    if (m_dependent && !MarkBaseViewStereoscopic())
      CloseDependentView();
    return packet;
  }

  if (packet->iStreamId != m_baseVideoStreamId)
    return packet;

  CheckDependentView();

  // Hades: a packet without a time is handed on as it is, as it always was, and nothing is
  // concluded from it (KODI::MULTIVIEW::IsPictureAlone() says why: the second field of a
  // picture, whose second view came with the first. Not verified: that takes a disc whose 3D
  // video is coded in fields.)
  if (!KODI::MULTIVIEW::IsPictureAlone(packet->pts != DVD_NOPTS_VALUE))
    return packet;

  // Hades: from here on, every way out without the second view is a picture that the decoder
  // got alone (KODI::MULTIVIEW::Rejoin): one that passes while no clip of a second view is
  // open (the play item names none, its clip does not open, or the playlist is being read
  // again by the other thread), one of a clip that was given up, and one that the second view
  // did not meet.
  if (!m_dependent)
  {
    KODI::MULTIVIEW::WentAlone(m_rejoin);
    return packet;
  }

  if (m_placingGivenUp)
    return WentAlone(packet);

  // Hades: (see ReadDependent())
  m_readsLeft = KODI::MULTIVIEW::DISC_READS_PER_PICTURE;

  if (m_resyncPending)
    AlignDependent(packet->pts);

  if (!m_pendingDependent)
    m_pendingDependent = ReadDependent();

  // Catch the dependent view up with the base view, dropping whatever it left behind. An
  // implausibly large gap means the base timestamp is wrong rather than the dependent view
  // being behind, so leave the dependent view where it is and let the next access unit sort
  // it out.
  while (m_pendingDependent)
  {
    const double gap{packet->pts - (m_pendingDependent->pts + m_ptsOffset)};
    if (gap <= PTS_MATCH_TOLERANCE || gap > MAX_CATCH_UP)
      break;

    CDVDDemuxUtils::FreeDemuxPacket(m_pendingDependent);
    m_pendingDependent = ReadDependent();
  }

  if (m_pendingDependent &&
      std::abs(m_pendingDependent->pts + m_ptsOffset - packet->pts) <= PTS_MATCH_TOLERANCE)
  {
    DemuxPacket* dependent{m_pendingDependent};
    m_pendingDependent = nullptr;
    m_unmergedBase = 0;
    // (Hades: the two views met)
    m_placedWithoutPair = 0;

    return Append(packet, dependent);
  }

  // Hades: one line when the clip of the second view gives nothing more before the base view
  // does. (Its end and a read that failed cannot be told apart from here: the stream that
  // reads the clip reports its end for any read that returns nothing.)
  if (m_dependentEnded && !m_loggedEnded && !m_aborted)
  {
    m_loggedEnded = true;
    CLog::Log(LOGINFO,
              "CDVDDemuxBluray3D - clip {:05}: the clip of the second view gives nothing more "
              "(it has ended, or a read of it failed); the pictures of the base view that still "
              "come go on alone",
              m_dependentClip);
  }

  // The dependent view is ahead and the base view has yet to catch up, which never lasts
  // long in a title that is playing properly, so a run of unpaired access units means it has
  // lost its place - a clip joined without continuous timestamps, say. Put it back where the
  // base view is, but not more than once in a while, and not when it has simply run out:
  // placing it again then only re-reads the clip to its end.
  if (!m_dependentEnded && ++m_unmergedBase > MAX_UNMERGED &&
      (m_lastRealignPts == DVD_NOPTS_VALUE ||
       std::abs(packet->pts - m_lastRealignPts) > REALIGN_INTERVAL))
  {
    m_lastRealignPts = packet->pts;
    if (KODI::MULTIVIEW::PlacedAgain(m_placedWithoutPair))
    {
      ++m_placedWithoutPair;
      m_resyncPending = true;
      // Hades: one line each time
      CLog::Log(LOGINFO,
                "CDVDDemuxBluray3D - clip {:05}: {} pictures in a row went on without their "
                "second view; it is placed again at the base view ({} ms)",
                m_dependentClip, m_unmergedBase,
                static_cast<int64_t>(DVD_TIME_TO_MSEC(packet->pts)));
    }
    else
    {
      // Hades: each placing is a seek in the clip and a read of it. A clip that was placed
      // again and again without the two views ever meeting is left alone.
      m_placingGivenUp = true;
      CLog::Log(LOGINFO,
                "CDVDDemuxBluray3D - clip {:05}: its second view was placed {} times at the "
                "base view and never met it; the base view of this clip plays alone until a "
                "seek ({} ms)",
                m_dependentClip, m_placedWithoutPair,
                static_cast<int64_t>(DVD_TIME_TO_MSEC(packet->pts)));
    }
  }

  return WentAlone(packet);
}

void CDVDDemuxBluray3D::CheckDependentView()
{
  unsigned int clip{0};
  std::string codec;
  std::chrono::milliseconds inTime{0};
  unsigned int playItem{0};
  bool baseViewIsRightEye{false};
  const char* why{nullptr};
  if (!m_bluray->GetStereoscopicClip(clip, codec, inTime, playItem, baseViewIsRightEye, why))
  {
    // The play item now being read has no second eye of its own.
    if (m_dependent)
      CloseDependentView();
    m_unopenableClip = -1;
    // Hades: one line when that begins, not one for each picture
    if (m_secondViewNamed != 0)
    {
      m_secondViewNamed = 0;
      CLog::Log(LOGINFO,
                "CDVDDemuxBluray3D - play item {} has no second view ({}): its base view plays "
                "alone",
                playItem, why ? why : "its playlist names none");
    }
    return;
  }
  m_secondViewNamed = 1;

  if (m_dependent && static_cast<int>(clip) == m_dependentClip)
    return;

  if (static_cast<int>(clip) == m_unopenableClip)
    return;

  OpenDependentView();
}

void CDVDDemuxBluray3D::FlushDependent()
{
  if (m_pendingDependent)
  {
    CDVDDemuxUtils::FreeDemuxPacket(m_pendingDependent);
    m_pendingDependent = nullptr;
  }

  m_dependentEnded = false;
  m_bluray->GetOffsetMetadata()->Flush();

  if (m_dependent)
    m_dependent->Flush();

  // Where the base view has landed is not known until it hands over a packet - a seek moves
  // the play item as well as the position, and the clip the dependent view has to come from
  // moves with it. Place the dependent view once there is a base view timestamp to place it
  // against.
  m_resyncPending = true;
  m_lastRealignPts = DVD_NOPTS_VALUE;
  m_unopenableClip = -1;

  // Hades: a seek or a flush starts the decoder anew, and with it what is remembered of what
  // the decoder got (KODI::MULTIVIEW::Rejoin: this is the only place where it starts anew);
  // and a clip that was left alone gets another chance
  m_rejoin = {};
  m_placedWithoutPair = 0;
  m_placingGivenUp = false;
  m_loggedEnded = false;
}

void CDVDDemuxBluray3D::PlaceDependent(double targetMs)
{
  m_resyncPending = false;

  if (m_pendingDependent)
  {
    CDVDDemuxUtils::FreeDemuxPacket(m_pendingDependent);
    m_pendingDependent = nullptr;
  }

  m_dependentEnded = false;
  m_unmergedBase = 0;
  m_bluray->GetOffsetMetadata()->Flush();

  if (!m_dependent)
    return;

  m_dependent->Flush();
  m_dependent->SeekTime(std::max(0.0, targetMs), true, nullptr);
}

void CDVDDemuxBluray3D::SeekDependent(std::chrono::milliseconds inTime)
{
  const double target{static_cast<double>(inTime.count()) - SEEK_BACK_OFF_MS};

  CLog::Log(LOGDEBUG,
            "CDVDDemuxBluray3D - placing the dependent view at {}ms for a play item starting at "
            "{}ms",
            static_cast<int64_t>(std::max(0.0, target)), inTime.count());

  PlaceDependent(target);
}

void CDVDDemuxBluray3D::AlignDependent(double basePts)
{
  // Convert the base view timestamp to the dependent view's own timeline.
  const double target{DVD_TIME_TO_MSEC(basePts - m_ptsOffset) - SEEK_BACK_OFF_MS};

  CLog::Log(LOGDEBUG, "CDVDDemuxBluray3D - placing the dependent view at {}ms for a base view "
                      "at {}ms",
            static_cast<int64_t>(std::max(0.0, target)),
            static_cast<int64_t>(DVD_TIME_TO_MSEC(basePts)));

  PlaceDependent(target);
}

bool CDVDDemuxBluray3D::SeekTime(double time, bool backwards, double* startpts)
{
  if (!m_base)
    return false;

  if (!m_base->SeekTime(time, backwards, startpts))
    return false;

  FlushDependent();

  return true;
}

bool CDVDDemuxBluray3D::SeekChapter(int chapter, double* startpts)
{
  if (!m_base)
    return false;

  if (!m_base->SeekChapter(chapter, startpts))
    return false;

  FlushDependent();

  return true;
}

void CDVDDemuxBluray3D::Flush()
{
  if (m_base)
    m_base->Flush();

  FlushDependent();
}

bool CDVDDemuxBluray3D::Reset()
{
  if (!m_base)
    return false;

  if (!m_base->Reset())
    return false;

  // The base demuxer has been opened afresh and its stream list with it.
  FindBaseVideoStream();

  // A dependent view demuxer cannot be reset in place: resetting re-probes the clip from
  // wherever its input stream was left rather than from the start, which fails and leaves
  // the demuxer holding an unopened format context that crashes inside libavformat on the
  // next seek. Let it go and open the clip the play item names afresh - now, not on the next
  // base view access unit. The navigator resets the demuxer at every play item of a menu, and
  // on a still the probe that follows consumes the one video access unit there is, so a
  // reopen left to that packet never happens.
  CloseDependentView();
  FlushDependent();
  CheckDependentView();

  return true;
}

void CDVDDemuxBluray3D::Abort()
{
  m_aborted = true;

  if (m_base)
    m_base->Abort();

  std::unique_lock lock(m_dependentSection);
  if (m_dependent)
    m_dependent->Abort();
}

int CDVDDemuxBluray3D::GetChapterCount()
{
  return m_base ? m_base->GetChapterCount() : 0;
}

int CDVDDemuxBluray3D::GetChapter()
{
  return m_base ? m_base->GetChapter() : 0;
}

void CDVDDemuxBluray3D::GetChapterName(std::string& strChapterName, int chapterIdx)
{
  if (m_base)
    m_base->GetChapterName(strChapterName, chapterIdx);
}

std::chrono::milliseconds CDVDDemuxBluray3D::GetChapterPos(int chapterIdx)
{
  return m_base ? m_base->GetChapterPos(chapterIdx) : std::chrono::milliseconds(0);
}

void CDVDDemuxBluray3D::SetSpeed(int iSpeed)
{
  if (m_base)
    m_base->SetSpeed(iSpeed);
}

void CDVDDemuxBluray3D::FillBuffer(bool mode)
{
  if (m_base)
    m_base->FillBuffer(mode);
}

int CDVDDemuxBluray3D::GetStreamLength()
{
  return m_base ? m_base->GetStreamLength() : 0;
}

CDemuxStream* CDVDDemuxBluray3D::GetStream(int64_t demuxerId, int iStreamId) const
{
  // Through the base class, as the single argument override in CDVDDemuxFFmpeg hides this.
  const CDVDDemux* base{m_base.get()};
  return base ? base->GetStream(demuxerId, iStreamId) : nullptr;
}

CDemuxStream* CDVDDemuxBluray3D::GetStream(int iStreamId) const
{
  return m_base ? m_base->GetStream(iStreamId) : nullptr;
}

std::vector<CDemuxStream*> CDVDDemuxBluray3D::GetStreams() const
{
  return m_base ? m_base->GetStreams() : std::vector<CDemuxStream*>{};
}

int CDVDDemuxBluray3D::GetNrOfStreams() const
{
  return m_base ? m_base->GetNrOfStreams() : 0;
}

int CDVDDemuxBluray3D::GetPrograms(std::vector<ProgramInfo>& programs)
{
  return m_base ? m_base->GetPrograms(programs) : 0;
}

void CDVDDemuxBluray3D::SetProgram(int progId)
{
  if (m_base)
    m_base->SetProgram(progId);
}

std::string CDVDDemuxBluray3D::GetFileName()
{
  return m_base ? m_base->GetFileName() : std::string{};
}

std::string CDVDDemuxBluray3D::GetStreamCodecName(int64_t demuxerId, int iStreamId)
{
  CDVDDemux* base{m_base.get()};
  return base ? base->GetStreamCodecName(demuxerId, iStreamId) : std::string{};
}

std::string CDVDDemuxBluray3D::GetStreamCodecName(int iStreamId)
{
  return m_base ? m_base->GetStreamCodecName(iStreamId) : std::string{};
}

bool CDVDDemuxBluray3D::EnableStream(int64_t demuxerId, int id, bool enable)
{
  return m_base ? m_base->EnableStream(demuxerId, id, enable) : false;
}

void CDVDDemuxBluray3D::OpenStream(int64_t demuxerId, int id)
{
  if (m_base)
    m_base->OpenStream(demuxerId, id);
}

void CDVDDemuxBluray3D::SetVideoResolution(unsigned int width, unsigned int height)
{
  if (m_base)
    m_base->SetVideoResolution(width, height);
}
