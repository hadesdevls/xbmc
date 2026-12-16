/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief When the GUI pass of a frame whose GUI is composited over the picture from its FBO can
 *        be left out (native Dolby Vision output, and the HDR10/HLG composite of the GUI, which
 *        includes Dolby Vision rebuilt as HDR10), and why the frames that have something over the
 *        picture have it
 *
 * Kodi leaves the GUI pass out of a frame when no control marked itself dirty (the dirty-driven
 * skip of CApplication::FrameMove()), but only where the video has a plane of its own
 * (IsRenderingVideoLayer()): with the video drawn by the render pass, the window of the video and
 * its control mark themselves dirty in every frame, so that the pass that draws the picture keeps
 * running. Where the GUI is composited (native Dolby Vision output, HDR10 and HLG), the picture is
 * drawn by RenderEx(), after the GUI pass and whatever it did, and the GUI goes over it from its
 * FBO (CompositeGui()): the FBO of the frame before holds, to the bit, what drawing the GUI again
 * would put in it, wherever nothing dirtied itself. Leaving the pass out (the walk of every
 * control and its draw calls, on a GPU that is also doing the packing) changes nothing that is
 * sent to the display.
 *
 * This class only decides, from facts the window system gathers, and counts. The facts that make
 * the content of the FBO something other than the last frame drawn are each a reason to draw:
 * the setting, a GUI that is not composited, an FBO
 * that was made after the last frame was drawn (or has not been drawn into yet), the menus in
 * Dolby Vision (their frames are made of the FBO), partial redraws (the FBO would hold only what
 * changed), stereoscopic 3D (two passes), the debug information of the player over the picture
 * (it changes without marking anything dirty),
 * a frame with the GUI that was not seen yet by the picture's pass (what it was over was not
 * known), a frame before without a picture of the video drawn by RenderEx() (graphics of a disc
 * menu without a picture are drawn by the GUI pass). A capture marks the window manager dirty
 * itself (CApplication::FrameMove()). Subtitles are no reason: they mark the GUI dirty where they
 * come, change or go (OVERLAY::CRenderer::PrepareOverlays(), OverlayVisibleSet.h), and a mark made
 * after the windows were processed takes the skip back in that frame (CApplication::FrameMove()),
 * so the GUI pass is drawn for a subtitle in the frame it comes with, and left out while it stays.
 */
class CDVGuiReuse
{
public:
  struct Facts
  {
    bool setting = true; //!< advancedsettings.xml <video><dvguireuse>, on by default
    bool native = false; //!< native Dolby Vision output is captured (not a reason: told in the log)
    bool compositing = false; //!< the GUI is composited (the FBO and the composite exist)
    bool fboReady = false; //!< the FBO is valid, of the size of the output
    bool menus = false; //!< the menus in Dolby Vision are on, or the setting is
    bool partial = false; //!< advancedsettings.xml asks for partial redraws
    bool stereo = false; //!< a stereoscopic mode
    bool overlays = false; //!< the debug information of the player is over the picture
    bool seen = false; //!< a frame whose GUI was drawn went through the picture's pass since
    //!< the FBO was made, and its elements are known
    bool video = false; //!< RenderEx() drew the picture in the frame before: a disc
    //!< menu without a picture, or a renderer that is not configured, draws its
    //!< graphics in the GUI pass, and changes them where nothing says so
  };

  enum class Why
  {
    NONE, //!< the pass may be left out
    SETTING,
    NO_COMPOSITE,
    FBO,
    MENUS,
    PARTIAL,
    STEREO,
    OVERLAYS,
    NOT_SEEN,
    NO_VIDEO,
  };

  static Why Check(const Facts& f)
  {
    if (!f.setting)
      return Why::SETTING;
    if (!f.compositing)
      return Why::NO_COMPOSITE;
    if (!f.fboReady)
      return Why::FBO;
    if (f.menus)
      return Why::MENUS;
    if (f.partial)
      return Why::PARTIAL;
    if (f.stereo)
      return Why::STEREO;
    if (f.overlays)
      return Why::OVERLAYS;
    if (!f.seen)
      return Why::NOT_SEEN;
    if (!f.video)
      return Why::NO_VIDEO;
    return Why::NONE;
  }

  static const char* Text(Why why)
  {
    switch (why)
    {
      case Why::NONE:
        return "nothing";
      case Why::SETTING:
        return "turned off in advancedsettings.xml (video/dvguireuse)";
      case Why::NO_COMPOSITE:
        return "the GUI is not composited";
      case Why::FBO:
        return "the FBO of the GUI is not ready";
      case Why::MENUS:
        return "the menus in Dolby Vision are on";
      case Why::PARTIAL:
        return "advancedsettings.xml asks for partial redraws of the GUI";
      case Why::STEREO:
        return "a stereoscopic mode";
      case Why::OVERLAYS:
        return "the debug information of the player is over the picture (subtitles mark the GUI "
               "dirty where they change)";
      case Why::NOT_SEEN:
        return "no frame of the GUI has been seen by the picture's pass yet";
      case Why::NO_VIDEO:
        return "the frame before had no picture of the video drawn under the GUI";
    }
    return "?";
  }

  //! What a frame that is not drawn directly has over its picture
  enum class Over
  {
    GUI, //!< GUI elements
    OVERLAYS, //!< subtitles or the debug information, no GUI element
    CAPTURE, //!< a capture reads the picture
  };

  //! The over-picture classification of a frame (a capture first: it makes every frame whole)
  //! Whether a frame counts for the frame counter of the GUI (System.FPS): one whose GUI was drawn,
  //! and one whose GUI pass was left out, which goes to the screen all the same
  static bool CountsAsFrame(bool rendered, bool reused) { return rendered || reused; }

  //! Whether a frame is swapped and goes to the screen as a drawn one (PresentRender()): one whose
  //! GUI pass drew (Kodi's Render() says rendered of its GUI pass alone), and one whose GUI pass
  //! was left out where the picture and the GUI over it were drawn into the window's buffer all
  //! the same (the HDR10/HLG composite: the buffer cleared by EndGuiComposite(), the picture drawn
  //! by RenderEx(), the GUI composited from its FBO). Native Dolby Vision output presents its
  //! frames its own way, whatever this says.
  static bool Presents(bool rendered, bool backDrawn) { return rendered || backDrawn; }

  static Over Classify(bool captured, bool guiElements)
  {
    return captured ? Over::CAPTURE : guiElements ? Over::GUI : Over::OVERLAYS;
  }

  struct Counts
  {
    unsigned int gui = 0; //!< frames composed because GUI elements were over the picture
    //! ... of those, whose GUI pass was left out (the FBO of the frame before)
    unsigned int guiReused = 0;
    unsigned int overlays = 0; //!< ... because of subtitles or debug information alone
    unsigned int capture = 0; //!< ... because a capture waited for the frame
    unsigned int passesSkipped = 0; //!< GUI passes left out (drawn directly or not)
    unsigned int scissored = 0; //!< composites of the GUI drawn under rectangles of the tile mask
    unsigned int rects = 0; //!< ... and the rectangles of them
    int window = -1; //!< the window or dialog that was on top when the line was taken
  };

  void Frame(Over over, bool reused)
  {
    switch (over)
    {
      case Over::GUI:
        ++m_counts.gui;
        m_counts.guiReused += reused ? 1 : 0;
        break;
      case Over::OVERLAYS:
        ++m_counts.overlays;
        break;
      case Over::CAPTURE:
        ++m_counts.capture;
        break;
    }
  }

  //! The pass of a frame was left out
  void Skipped() { ++m_counts.passesSkipped; }

  //! The composite of a frame was drawn under that many scissor rectangles
  void Scissored(unsigned int rects, bool native = true)
  {
    if (native)
    {
      ++m_counts.scissored;
      m_counts.rects += rects;
    }
    else
    {
      ++m_hdrScissored;
      m_hdrRects += rects;
    }
  }

  //! The reason that the last ask said no, told once when it changes (empty: nothing to tell)
  //! (an ask is made once a frame: a reason that lasts is not told again)
  std::string Declined(Why why, bool native)
  {
    if (m_told && why == m_lastAsked && native == m_lastNative)
      return std::string();
    m_told = true;
    m_lastAsked = why;
    m_lastNative = native;
    const std::string path = native ? "DVBridge" : "HDR GUI";
    if (why == Why::NONE)
      return path + ": the GUI pass of a frame is left out where no control is dirty: the GUI "
                    "over the picture is the FBO of the frame before, the same bytes "
                    "(video/dvguireuse)";
    return path + ": the GUI pass is drawn in every frame: " + Text(why) + " (video/dvguireuse)";
  }

  //! The HDR composite (not native Dolby Vision): a frame, and whether its GUI pass was left out
  void HdrFrame(bool skipped)
  {
    ++m_hdrFrames;
    m_hdrSkipped += skipped ? 1 : 0;
  }

  //! ... the GUI was drawn over the picture in a frame (its FBO holds something: the whole quad, or
  //! the rectangles of the tile mask); a frame whose FBO holds nothing draws nothing
  void HdrDrawn() { ++m_hdrDrawn; }

  //! ... and the line of a span of it (empty where there were no frames), headed by what is
  //! composited (Hades: "HDR GUI", or "SDR BT.2020 GUI" for SDR of BT.2020 sent as it is)
  std::string HdrLine(const char* what = "HDR GUI")
  {
    if (!m_hdrFrames)
      return std::string();
    std::string s = std::string(what) + ": last span: " + std::to_string(m_hdrFrames) +
                    " frames with the GUI composited over the picture, the GUI pass of " +
                    std::to_string(m_hdrSkipped) + " of them left out (video/dvguireuse), " +
                    "the GUI drawn over the picture in " + std::to_string(m_hdrDrawn) +
                    " of them (where it holds something)";
    if (m_hdrScissored)
      s += "; " + std::to_string(m_hdrScissored) + " composites drawn under " +
           std::to_string(m_hdrRects) +
           " scissor rectangles of the tile mask of the GUI (the same quad, only where the GUI "
           "reaches; video/dvguiscissor)";
    m_hdrFrames = m_hdrSkipped = m_hdrScissored = m_hdrRects = m_hdrDrawn = 0;
    return s;
  }

  //! The counts of the span since the last line, and their text
  std::string Line(int window)
  {
    m_counts.window = window;
    const Counts c = m_counts;
    m_counts = Counts();
    std::string s;
    if (c.gui || c.overlays || c.capture)
    {
      s = "; frames composed: " + std::to_string(c.gui) + " with GUI elements (" +
          std::to_string(c.guiReused) + " of them from the FBO of the frame before, the GUI pass " +
          "left out), " + std::to_string(c.overlays) +
          " with subtitles or debug information only, " + std::to_string(c.capture) +
          " for a capture (the window on top: " + std::to_string(c.window) + ")";
      if (c.scissored)
        s += "; " + std::to_string(c.scissored) + " composites of the GUI drawn under " +
             std::to_string(c.rects) +
             " scissor rectangles of the tile mask (the same quad, only where the GUI reaches; "
             "video/dvguiscissor)";
    }
    else if (c.passesSkipped)
      s = "; " + std::to_string(c.passesSkipped) + " GUI passes left out";
    return s;
  }

  //! Forget what was asked: the output begins again
  void Restart()
  {
    m_told = false;
    m_hdrFrames = m_hdrSkipped = m_hdrScissored = m_hdrRects = m_hdrDrawn = 0;
  }

private:
  Counts m_counts;
  Why m_lastAsked = Why::NONE;
  bool m_lastNative = false;
  bool m_told = false; //!< the first ask of an output is told whatever it says
  unsigned int m_hdrFrames = 0;
  unsigned int m_hdrSkipped = 0;
  unsigned int m_hdrScissored = 0;
  unsigned int m_hdrRects = 0;
  unsigned int m_hdrDrawn = 0;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
