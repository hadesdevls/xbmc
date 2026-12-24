/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/iimage.h"
#include "rendering/capture/CapturePixels.h"

#include <cstdint>
#include <memory>
#include <string>

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
}

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

//! \brief What a capture request wants copied out.
//!
//! Captures are served by taps: points in the render loop where a finished
//! frame is copied out before it is overwritten. There are two, and they see
//! different pixels because they run at different moments:
//! - the video-only tap (CRenderManager::ServiceVideoCaptures) runs right after
//!   the video is presented, before any GUI, OSD or subtitle is drawn;
//! - the composite tap (ServiceCaptureTaps in Application.cpp) runs after
//!   compositing, before the swap.
//! VIDEO is served by the first, COMPOSITE by the second, and BOTH by each in
//! turn in one frame, yielding a video-only and a composite capture told apart
//! by CaptureResult::content.
enum class CaptureContent
{
  COMPOSITE,
  VIDEO,
  BOTH,
};

enum class CaptureCadence
{
  ONESHOT,
  CONTINUOUS,
};

enum class CaptureFormat
{
  BGRA8, //!< 8-bit BGRA, requantized from the output depth during the copy
  NATIVE, //!< the output surface's coding at its native depth
};

struct CaptureSpec
{
  CaptureContent content{CaptureContent::COMPOSITE};
  CaptureCadence cadence{CaptureCadence::ONESHOT};
  //! 0x0 requests the native output size; nonzero requests a scaled capture
  unsigned int width{0};
  unsigned int height{0};
  CaptureFormat format{CaptureFormat::BGRA8};
  //! Hades: with VIDEO, the frame of the video alone at the video's own size: the part of its
  //! picture that Kodi shows, one pixel of it to one of the capture, as it is drawn for the display
  //! (VideoFrameCapture.h, CRenderManager::ServiceVideoFrame()); width and height are not read
  bool videoOwnSize{false};
};

struct CaptureResult
{
  //! the captured bytes; read on the consumer thread via CScopedCapturePixels
  std::shared_ptr<ICapturePixels> pixels;
  unsigned int width{0};
  unsigned int height{0};
  //! signed ffmpeg linesize; negative when the delivered bytes are bottom-up
  int stride{0};
  //! source coding of the bytes, handed straight to swscale by the consumer
  AVPixelFormat format{AV_PIX_FMT_NONE};
  ImageColorMetadata color;
  //! which tap produced this result; stamped at delivery so a BOTH consumer
  //! knows whether it holds the video-only or the composite capture
  CaptureContent content{CaptureContent::COMPOSITE};
  //! HDR mastering/light metadata of the captured content, carried verbatim so
  //! an SDR tonemap has the same source peak the thumbnail extractor uses
  bool hasDisplayMetadata{false};
  AVMasteringDisplayMetadata displayMetadata{};
  bool hasLightMetadata{false};
  AVContentLightMetadata lightMetadata{};
  //! Hades: a capture of CaptureSpec::videoOwnSize: whether it is at the video's own size (else at
  //! the size the video is shown), how it was made, for kodi.log, and, where none could be made
  //! (pixels empty), why
  bool videoOwnSize{false};
  std::string videoHow;
  std::string videoWhyNot;
};

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
