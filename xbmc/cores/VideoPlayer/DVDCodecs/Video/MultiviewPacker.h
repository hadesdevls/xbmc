/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/MultiviewChoice.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

struct AVBufferPool;
struct AVCodec;
struct AVFrame;

namespace KODI::MULTIVIEW
{
/*!
 * \brief The decoder that outputs both views of a stream of this codec, where this build of
 *        FFmpeg has one: h264_mvc for H.264 (DECODER_NAME), FFmpeg's own HEVC decoder where it
 *        takes the option that asks for the views (HEVC_DECODER_NAME, DECODER_VIEWS_OPTION: FFmpeg
 *        7.1 and later); nothing for any other codec
 * \param codecId an AVCodecID
 */
const AVCodec* DecoderOfTwoViews(int codecId);
} // namespace KODI::MULTIVIEW

/*!
 * \brief Hades: the memory that pictures of two views are joined in, kept from one to the next
 *
 * A picture of 2x3840x2160 in 10 bits takes 50 MB, which a new allocation would map and fault in
 * page by page at each picture (measured as the image builds Kodi, on a Ryzen 9 7950X3D: 28.6 ms a
 * picture at 2160p per eye, against 3.8 ms from a pool). Shared by the packer and by the pictures
 * that are not joined yet (CMultiviewPair), which can be after it, on another thread.
 */
class CMultiviewPools
{
public:
  CMultiviewPools() = default;
  ~CMultiviewPools();
  CMultiviewPools(const CMultiviewPools&) = delete;
  CMultiviewPools& operator=(const CMultiviewPools&) = delete;

  //! The planes of a frame of a format and size
  bool Get(AVFrame& frame);

private:
  std::mutex m_lock;
  AVBufferPool* m_pools[4]{};
  size_t m_sizes[4]{};
};

/*!
 * \brief Hades: a picture of two views that are still apart, where the decoder wrote them
 *
 * Joining two views of 4K in 10 bits reads 50 MB and writes 50 MB, and uploading what results reads
 * them again: with a graphics card that shares the memory, 20 ms a picture at 48 pictures a second
 * (Radeon 780M). A renderer that uploads each view to its half of the texture needs no joined
 * picture, and a picture that is skipped for being late needs neither. Who reads the planes gets
 * them joined then, the same bytes that CMultiviewPacker would have made.
 *
 * The frame of the packer holds one in place of its planes (no data, and this in the first buffer).
 */
class CMultiviewPair
{
public:
  //! The pair that a frame holds, while it holds it; null where the frame has planes of its own
  static CMultiviewPair* Of(const AVFrame* frame);

  //! The planes of both views in one picture; joined at the first call. False: no memory
  bool GetPlanes(uint8_t* (&planes)[3], int (&strides)[3]);
  const AVFrame& Left() const { return *m_halves[0]; }
  const AVFrame& Right() const { return *m_halves[1]; }

private:
  friend class CMultiviewPacker;
  CMultiviewPair() = default;
  ~CMultiviewPair();
  CMultiviewPair(const CMultiviewPair&) = delete;
  CMultiviewPair& operator=(const CMultiviewPair&) = delete;

  //! Puts a pair of these halves in a frame that has its format and size but no planes
  static bool Put(AVFrame& frame,
                  const AVFrame* const halves[2],
                  std::shared_ptr<CMultiviewPools> pools);

  std::mutex m_lock;
  AVFrame* m_halves[2]{};
  AVFrame* m_joined{nullptr}; //!< the picture of the two, once asked for
  int m_format{-1}; //!< of that picture
  int m_width{0};
  int m_height{0};
  std::shared_ptr<CMultiviewPools> m_pools;
};

/*!
 * \brief Makes one picture of the two views of an access unit
 *
 * The decoder of a stream that codes its two eyes as two views (H.264 MVC, MV-HEVC) gives each
 * view as a picture of its own. Kodi shows a stereoscopic video from one picture that holds both eyes,
 * so the two pictures of an access unit are put side by side here, at their full size, the left
 * eye on the left, and that picture goes on as the picture of the decoder. Views that NVIDIA's
 * decoder gave in P010 (copied from the card) go into a picture of planar 10 bits, which Kodi's
 * renderers take, in the same pass; and where the stream carries a disparity adjustment, each eye
 * is moved sideways by half of it on the way.
 *
 * What is decided is in KODI::MULTIVIEW (MultiviewChoice.h): which pictures belong together,
 * and that a base view without its second view goes out alone, in both halves, while a second
 * view without its base view is never shown. Here are the pictures themselves.
 */
class CMultiviewPacker
{
public:
  /*!
   * \param baseEye the eye of the base view, as the container says it
   * \param eyeFromPictures a picture of the base view may say its own eye, which is believed
   *        first (MV-HEVC: KODI::MULTIVIEW::EyeOfBaseView())
   */
  explicit CMultiviewPacker(KODI::MULTIVIEW::BaseEye baseEye, bool eyeFromPictures = false);

  /*!
   * \brief (Hades) Let the views apart where nothing is done to them but putting them side by side
   *        (planar 4:2:0 as the renderers take it, no eye moved): the picture that goes out holds a
   *        CMultiviewPair in place of planes. Not before this is called
   */
  void LeaveApart() { m_leaveApart = true; }

  ~CMultiviewPacker();

  CMultiviewPacker(const CMultiviewPacker&) = delete;
  CMultiviewPacker& operator=(const CMultiviewPacker&) = delete;

  //! Whether it can be used (it could get what it needs)
  bool IsValid() const { return m_waiting && m_packed; }

  enum class Result
  {
    NONE, //!< no picture goes out yet
    PICTURE, //!< the frame holds the picture that goes out
    FAILED, //!< a picture could not be made: the second view is given up (see GivenUp())
  };

  /*!
   * \brief Takes a picture that the decoder gave
   * \param frame the picture. It is taken; when a picture goes out, it holds that one, and else
   *        nothing
   */
  Result Add(AVFrame* frame);

  /*!
   * \brief The decoder has no more pictures: a base view that still waits goes out alone
   * \param frame as for Add(), with nothing in it at first
   */
  Result Flush(AVFrame* frame);

  /*!
   * \brief The pictures from before are not followed by those to come (a seek)
   * \param behind (Hades) the playback was behind: the pictures are let go because the sound ran
   *        out while the picture was late (KODI::MULTIVIEW::PaceAfterFlush())
   */
  void Reset(bool behind = false);

  /*!
   * \brief The disparity adjustment of the stream (Apple's spatial video), in ten-thousandths of
   *        the width of a view: each eye is moved sideways by half of it as it is put in its half,
   *        the edge it leaves empty (KODI::MULTIVIEW::LeftEyeShift()); 0, as at first, moves
   *        nothing
   */
  void SetDisparityAdjustment(int adjustment) { m_disparity = adjustment; }

  //! A packet went to the decoder, which took it or refused it
  void Sent(bool refused);

  //! The second view cannot be had for this stream, for a reason that is not one of the pictures
  void Fail(const char* reason);

  /*!
   * \brief Track playback delays separately from decoder wait time (KODI::MULTIVIEW::Paced()).
   */
  void Paced(bool late, bool judged);
  /*!
   * \brief (Hades) The same, with the work of the decoder since the picture before
   *        (KODI::MULTIVIEW::Worked()), so a long decoder wait can be detected sooner.
   * \param busyMs the time the player spent in the decoder since the picture before
   * \param fps the pictures a second of the video (0: not known)
   */
  void Paced(bool late, bool judged, double busyMs, double fps);
  /*!
   * \brief (Hades) The same, knowing where the time since the picture before went, so that only a
   *        decoder that holds the playback back is left (KODI::MULTIVIEW::WhoHoldsBack()). The time
   *        that Pack() took is added here.
   */
  void Paced(bool late, bool judged, KODI::MULTIVIEW::PairTimes times, double fps);
  //! (Hades) What held the playback back in the last window of KODI::MULTIVIEW::Paced()
  KODI::MULTIVIEW::HeldBy HeldBack() const { return m_pace.heldBy; }
  //! Whether playback fell behind or the decoder wait exceeded its limit
  bool Slow() const { return m_slow; }
  //! (Hades) ... and the time the player waited for the decoder then, in ms a picture (0: not
  //! known): KODI::MULTIVIEW::AfterSlow()
  double SlowMs() const { return m_slowMs; }

  //! Whether the stream should go back to the decoder of every other stream, for its base view
  bool GivenUp() const;
  //! ... and why, in words for the log
  const char* Reason() const;

  uint64_t Paired() const { return m_paired; }
  uint64_t Alone() const { return m_alone; }
  uint64_t Unshown() const { return m_unshown; }

private:
  bool Pack(const AVFrame* base, const AVFrame* other);
  //! (Hades) Whether the views can be left apart: the copy of them side by side is all there is to do
  static bool CanStayApart(const AVFrame* const halves[2], int packedFormat, int leftShift);
  //! (Hades) Pack(), its time measured
  bool PackTimed(const AVFrame* base, const AVFrame* other);
  void Judge(bool late, bool judged, const KODI::MULTIVIEW::PairTimes& times);
  void Keep(AVFrame* frame, const KODI::MULTIVIEW::View& view);
  void Forget();
  Result Out(AVFrame* frame, bool packed, bool paired);

  const KODI::MULTIVIEW::BaseEye m_baseEye;
  const bool m_eyeFromPictures;
  //! the eye that a picture said its base view is, once said in the log where the container says
  //! the other one
  bool m_eyeTold{false};
  int m_disparity{0};
  bool m_sizeTold{false}; //!< what the eyes are was said in the log
  KODI::MULTIVIEW::Pace m_pace;
  KODI::MULTIVIEW::Work m_work;
  KODI::MULTIVIEW::WorkSpan m_workSpan;
  //! (Hades) count windows since the start or a seek. Log the first three and every 30th.
  unsigned int m_workWindows{0};
  double m_packMs{0.0}; //!< (Hades) the time in Pack() since the last picture that was judged
  //! (Hades) what was last said to hold the playback back, and the windows held back since
  KODI::MULTIVIEW::HeldBy m_heldTold{KODI::MULTIVIEW::HeldBy::NOTHING};
  unsigned int m_heldWindows{0};
  //! Storage for either timing diagnostic. Fail() retains its address.
  std::string m_slowText;
  double m_slowMs{0.0};
  bool m_slow{false};
  AVFrame* m_waiting{nullptr}; //!< the picture that waits for the other view of its access unit
  std::optional<KODI::MULTIVIEW::View> m_waitingView; //!< ... and what it is, when one waits
  AVFrame* m_packed{nullptr}; //!< where a picture of two views is made
  //! ... in planes from these pools
  std::shared_ptr<CMultiviewPools> m_pools{std::make_shared<CMultiviewPools>()};
  bool m_leaveApart{false}; //!< (Hades) LeaveApart()
  std::optional<int> m_baseId; //!< the view that is the base view, once a picture named its view
  uint64_t m_paired{0}; //!< pictures of two views gone out
  uint64_t m_alone{0}; //!< base views gone out alone
  uint64_t m_aloneTold{1}; //!< the count of pictures without their second view that is said next
  uint64_t m_unshown{0}; //!< second views that came without their base view
  unsigned int m_refused{0}; //!< packets in a row that the decoder refused
  unsigned int m_unnamed{0}; //!< pictures in a row that came without the name of their view
  unsigned int m_withoutPicture{0}; //!< pictures in a row from the decoder of which none went out
  const char* m_failure{nullptr};
};
