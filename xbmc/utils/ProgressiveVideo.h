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
#include <optional>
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
  //! Hades: not progressive only because the VUI of a HEVC stream has frame_field_info_present_flag:
  //! the pic_struct of the picture timing SEIs of its access units can show that it is
  //! (HevcPictureTiming(), CPictureTimingProof)
  bool byPictureTiming{false};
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

//! Hades: a colour description of H.273 (the values of AVColorPrimaries, AVColorTransferCharacteristic
//! and AVColorSpace)
struct Colour
{
  int primaries{0};
  int transfer{0};
  int matrix{0};

  bool operator==(const Colour&) const = default;
};

/*!
 * \brief Hades: the colour description that FFmpeg's HEVC decoder gives every picture of a stream,
 *        from the VUI of its sequence parameter sets, known before its first picture
 *
 * FFmpeg 9's decoder takes the primaries, the transfer and the matrix of the VUI wherever it has a
 * colour description (hevc/hevcdec.c, export_stream_params()), whatever the container said, and a
 * value that libavutil does not name as unspecified (h2645_vui.c); an alternative transfer
 * characteristics SEI in the packets may still change the transfer (CDVHdr10Plus). Read with the
 * parse of Check().
 *
 * \param extradata the codec's parameter sets (hvcC or Annex B), as FFmpeg reads them
 * \return the description where every sequence parameter set in it has one and they all agree;
 * nothing where one has none, one is cut or invalid, one is of another layer, or there is none
 */
std::optional<Colour> HevcVuiColour(const uint8_t* extradata, size_t size);

/*!
 * \brief Hades: a pic_struct of the picture timing SEI (H.265, table D.2) and its
 *        source_scan_type that make a whole progressive picture: a frame (0), or a frame shown
 *        twice or three times (7, 8), from a source that is not interlaced (source_scan_type 1,
 *        progressive, or 2, unknown; 0 is interlaced). FFmpeg 9 marks a picture as interlaced for
 *        the fields (1, 2, 9 to 12); the frames of two fields (3 to 6) it does not mark, but they are
 *        interlaced video, and are not taken here either.
 */
constexpr bool WholeProgressiveFrame(unsigned int picStruct, unsigned int sourceScanType)
{
  return (picStruct == 0 || picStruct == 7 || picStruct == 8) && sourceScanType != 0;
}

//! Hades: what the picture timing SEIs of an access unit of HEVC say
struct PictureTiming
{
  bool found{false}; //!< a pic_timing SEI of the base layer was read
  bool wholeFrames{false}; //!< ... and each one says a whole progressive picture
  unsigned int picStruct{0}; //!< the first one's (or the first that is not a whole picture)
  unsigned int sourceScanType{0};
};

/*!
 * \brief Hades: the picture timing of a HEVC access unit whose sequence has
 *        frame_field_info_present_flag (Result::byPictureTiming)
 * \param lengthSize the length fields of its NAL units (HevcLengthSize()), 0 for Annex B
 */
PictureTiming HevcPictureTiming(const uint8_t* data, size_t size, int lengthSize);

//! Hades: the size of the length fields of the NAL units of a HEVC stream, from its extradata: an
//! hvcC record's (1 to 4); 0 for Annex B
int HevcLengthSize(const uint8_t* extradata, size_t size);

/*!
 * \brief Hades: whether the first access units of such a stream show that it is progressive, read
 *        before playback (CDVDDemuxFFmpeg::PrefetchForPictureTiming())
 *
 * FFmpeg's HEVC decoder marks a picture as interlaced only through the pic_struct of a picture
 * timing SEI, and keeps the last one for an access unit without one. PROGRESSIVE where MIN_TIMED
 * access units had their timing, each a whole progressive picture (WholeProgressiveFrame()), and none
 * said otherwise: the stream is then taken as progressive, as one without the flag is, from its first
 * choice of a mode on (one change of mode, not two). NOT_PROGRESSIVE at the first one that says
 * fields or interlaced video: as before. UNKNOWN otherwise (too few read): as before. A later picture
 * marked as interlaced still makes the stream not progressive for the rest of the file (the render
 * manager, CRenderManager::UpdateProgressive()), as for any stream. Pure: a test runs it on the host.
 */
class CPictureTimingProof
{
public:
  static constexpr unsigned int MIN_TIMED = 24;

  enum class Verdict
  {
    UNKNOWN,
    PROGRESSIVE,
    NOT_PROGRESSIVE,
  };

  void Add(const PictureTiming& timing)
  {
    ++m_units;
    if (!timing.found)
      return;
    ++m_timed;
    if (!timing.wholeFrames && !m_denied)
    {
      m_denied = true;
      m_deniedAt = m_units;
      m_picStruct = timing.picStruct;
      m_sourceScanType = timing.sourceScanType;
    }
  }
  Verdict Get() const
  {
    if (m_denied)
      return Verdict::NOT_PROGRESSIVE;
    return m_timed >= MIN_TIMED ? Verdict::PROGRESSIVE : Verdict::UNKNOWN;
  }
  //! nothing more to read
  bool Done() const { return Get() != Verdict::UNKNOWN; }
  unsigned int Units() const { return m_units; }
  unsigned int Timed() const { return m_timed; }
  //! where it was denied: the access unit, its pic_struct and source_scan_type
  unsigned int DeniedAt() const { return m_deniedAt; }
  unsigned int PicStruct() const { return m_picStruct; }
  unsigned int SourceScanType() const { return m_sourceScanType; }

private:
  unsigned int m_units{0};
  unsigned int m_timed{0};
  bool m_denied{false};
  unsigned int m_deniedAt{0};
  unsigned int m_picStruct{0};
  unsigned int m_sourceScanType{0};
};

//! Hades: what decides whether the picture timing of such a stream is read before playback
//! (PictureTimingNotNeeded())
struct PictureTimingNeed
{
  bool settingsRead{false}; //!< the four settings below were read
  bool adjustRefreshRate{true}; //!< videoplayer.adjustrefreshrate is not off
  bool vrrVideo{true}; //!< videoscreen.hadesvrrvideomode is not off
  bool userWhitelist{false}; //!< videoscreen.whitelist has modes
  bool wholeMultiple{false}; //!< videoscreen.hadeswholemultiple
  double fps{0.0}; //!< the frame rate that the demuxer gives the stream; 0 where it has none
};

/*!
 * \brief Hades: a refresh rate that Kodi's default whitelist takes only for a video known to be
 *        progressive: 30 Hz or less, but 24 Hz (CResolutionUtils::FindResolutionFromWhitelist(),
 *        ExactRateElsewhere.h RateTaken()). Of a rate that a video asks for, with a margin over the
 *        0.01 Hz within which a mode matches it: a mode that matches 23.976 is always taken.
 */
constexpr bool HalfRefreshRate(double rate)
{
  return rate > 0.0 && rate <= 30.02 && (rate < 23.92 || rate > 24.08);
}

/*!
 * \brief Hades: whether the picture timing of a HEVC stream that only it could make interlaced
 *        (Result::byPictureTiming) is read before playback, and if not, why
 *
 * Whether such a stream is progressive (CDVDStreamInfo::progressive) changes only Kodi's choice of
 * a mode for it:
 * - "Video at its own rate with VRR" takes only a progressive video (VRR_VIDEO::Decide());
 * - with a whitelist of the user, a mode that is a whole-number multiple of the frame rate is kept
 *   only for one (WholeMultipleKeep());
 * - without one, a mode of 30 Hz or less but 24 Hz is taken only for one (HalfRefreshRate()): the
 *   video's own rate, twice it or 2.5 times it (the steps of FindResolutionFromWhitelist(), and
 *   ExactRateElsewhere.h);
 * and none of that is asked with "Adjust display refresh rate" off. Where none of it can change, the
 * up to 1.5 s of reading ahead (CDVDDemuxFFmpeg::PrefetchForPictureTiming()) would delay the start
 * for nothing: a film at 23.976 with the VRR of videos off is not read. The frame rate is the
 * demuxer's, which the player's first choice uses. Where the settings could not be read, or the
 * stream has no frame rate, it is read, as before. Pure: a test runs it on the host.
 *
 * \return nullptr where it is read; else why not, for the log
 */
constexpr const char* PictureTimingNotNeeded(const PictureTimingNeed& n)
{
  if (!n.settingsRead)
    return nullptr;
  if (!n.adjustRefreshRate)
    return "\"Adjust display refresh rate\" is off: no mode is chosen for the video";
  if (n.vrrVideo)
    return nullptr;
  if (n.userWhitelist)
    return n.wholeMultiple ? nullptr
                           : "a whitelist of the user chooses the mode, whole-number multiples are "
                             "off, and \"Video at its own rate with VRR\" is off";
  // (twice the rate, or 2.5 times it, is 30 Hz or less only for a rate of 15 Hz or less, which is
  // such a refresh rate itself)
  if (!(n.fps > 0.0) || HalfRefreshRate(n.fps))
    return nullptr;
  return "at its frame rate Kodi chooses the same mode for a progressive video, and \"Video at "
         "its own rate with VRR\" is off";
}

/*!
 * \brief Hades: how far the picture timing is read ahead (CDVDDemuxFFmpeg::PrefetchForPictureTiming()):
 *        the packets held for the player (those the reads before it took count), their bytes, and
 *        the time spent reading. The packets of every stream count: a TrueHD track gives about 1200
 *        a second, and with a limit of 1200 the Dolby Vision profile 7 film of the test of 2026-11-19
 *        (TrueHD, two subtitle tracks) stopped at 19 of the 24 access units of its video, 497 KiB
 *        read, and was not known to be progressive. 4800 packets hold more than three seconds of such
 *        a track; the bytes keep the memory held and the time the delay at the start, as before.
 */
struct PictureTimingRead
{
  static constexpr size_t MAX_PACKETS = 4800;
  static constexpr size_t MAX_BYTES = 48 * 1024 * 1024;
  static constexpr int64_t MAX_MS = 1500;
};

//! Hades: whether the read ahead of the picture timing goes on (PictureTimingRead), and if not, why
//! (nullptr: it goes on)
constexpr const char* PictureTimingReadStops(size_t packets, size_t bytes, int64_t ms)
{
  return packets >= PictureTimingRead::MAX_PACKETS ? "the packets held"
         : bytes >= PictureTimingRead::MAX_BYTES   ? "the bytes held"
         : ms >= PictureTimingRead::MAX_MS         ? "the time to read"
                                                   : nullptr;
}
} // namespace PROGRESSIVE_VIDEO
