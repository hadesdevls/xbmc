/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: native Dolby Vision output that goes on from one video to the next, instead of
 *        ending and starting again around the change of mode between them
 *
 * A file opened while another plays (the next one of a list, "next", another file), or the next
 * one of a list after the one before ended, that both go out natively and want another mode, made
 * three changes of the display, or two: the ordinary output restored in the mode of the first
 * (with nvidia-drm, turned off and on), the mode of the second, and the start of its native output;
 * with the restoration joined to that mode, two. The transport is the same for both videos, and
 * its properties stay on the connector through a change of mode: the next frame of the transport
 * can carry the mode (a modeset allowed, its MODE_ID), in one commit.
 *
 * Moves(): a change of mode while native output has the output moves into it, without a
 * restoration: the output carries the transport (TransportOn()); the change is one that the
 * restoration could be joined to (CModeChangeHold::DVRestoreJoins(): atomic, on, same window, not
 * 3D, another mode); the new mode is a mode of the transport at a rate that the display takes for
 * native output; and a video takes it: the renderer that draws natively now, or, while the end
 * of the video before waits for a change of mode (EndDVBridgeAfterVideo()), the video that opens,
 * which VideoPlayer said goes out natively. Its first transport frame carries the change of mode,
 * told before it (CHeldModeAnnouncement::Held()).
 *
 * HandsOver(): the renderer of the next video is configured while native output still has the
 * output, waiting for the change of mode after the video before, or kept for the next video by a
 * move: the output is not restored when that renderer draws natively and keeps the output
 * surface (the 8-bit buffers of the transport). Its frames go on in the transport.
 *
 * Hades: the menus in Dolby Vision (CDVMenus) move the same way, into a mode of the menus or into the mode
 * of a video that opens and goes out natively, which then takes the output over from them (HandsOver(),
 * with waiting), or of an SDR video that opens and that they carry (videoscreen.hadesdvsdrvideo:
 * CDVMenus::CarriesSdr(), sdrOpens). Another video that opens ends their transport with its change.
 *
 * Hades: never into a mode, and never to a video, for another Dolby Vision signal than the one that the output
 * carries (otherSignal: Standard, Low-Latency, the HDMI 1.4b signalling). Their settings are read again as each
 * video starts; such a video ends the transport with its change of mode, and starts its own.
 *
 * Anything else ends native output as before. A frame that carries the mode and that the driver
 * refuses counts as any refused frame: the ordinary output comes back after them, in the new
 * mode, in one commit with it.
 *
 * This class only decides.
 */
class CDVModeMove
{
public:
  struct State
  {
    bool captured = false; //!< native output has the output
    bool transportLive = false; //!< ... and carries the transport
    bool disabled = false; //!< native output is disabled after a failure
    //! DVModeChangeJoins(): another mode of the window, on, not 3D (Hades: or of a new window,
    //! where the link starts from scratch: no move there)
    bool joins = false;
    bool transportMode = false; //!< the new mode carries the transport, at a rate taken
    bool rendererNative = false; //!< a renderer draws natively now
    bool endWaits = false; //!< the end of the video before waits for a change of mode
    bool nativeOpens = false; //!< VideoPlayer told of this change for a native video that opens
    //! Hades: the output brings its link up from scratch for native output (a dual-mode
    //! DisplayPort connector of nvidia-drm, NVIDIA_DUAL_MODE::LinkFromScratch()): the transport
    //! does not go on into another mode; it ends, the mode goes out, and it enters again
    bool linkFromScratch = false;
    //! Hades: the menus go out in the transport (CDVMenus), and no renderer draws natively
    bool menus = false;
    //! ... VideoPlayer told of this change for a video that opens (whatever its output)
    bool videoOpens = false;
    //! ... and that video is SDR, which the menus carry with the setting for it (CDVMenus::CarriesSdr())
    bool sdrOpens = false;
    //! Hades: native output holds the output in another Dolby Vision signal than the one that a video that
    //! starts now goes out in (the settings of Low-Latency and of the HDMI 1.4b signalling, read again as each
    //! video starts, or the display): the transport is never moved into a mode for it
    bool otherSignal = false;
  };

  static bool Moves(const State& s)
  {
    return s.captured && s.transportLive && !s.disabled && s.joins && s.transportMode &&
           !s.linkFromScratch &&
           !s.otherSignal &&
           ((s.rendererNative && !s.endWaits) || (s.endWaits && s.nativeOpens) ||
            // Hades: the menus in Dolby Vision go on into a mode of the menus, or into the mode of a
            // video that opens and goes out natively, or of an SDR video that they carry; not into that
            // of another video
            (s.menus && !s.rendererNative && !s.endWaits &&
             (s.nativeOpens || s.sdrOpens || !s.videoOpens)));
  }

  //! \param waiting the end of the video before waits for a change of mode, or a move keeps the
  //!        output for the next video
  //! \param otherSignal Hades: the output is held in another Dolby Vision signal than the one that
  //!        the video goes out in (State::otherSignal): it is not handed over; the video ends it
  static bool HandsOver(bool captured, bool picture, bool rendererNative, bool keepsSurface,
                        bool waiting, bool otherSignal)
  {
    if (otherSignal)
      return false;
    return captured && picture && rendererNative && keepsSurface && waiting;
  }

  //! How long a move keeps the output for a video whose renderer is not configured yet (its first
  //! picture, decoded): as long as a START hold waits for it (CModeChangeHold::START_MS)
  static constexpr int WAIT_MS = 3000;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
