/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \brief Hades: how often the controls of the player information are processed while it is open over
 *        a video (CGUIDialogPlayerProcessInfo, CGUIDialogHadesPlayerInfo; CGUIWindow::ProcessDue())
 *
 * The panel is an opaque plate over most of the picture, and many of its values change in almost every
 * frame (the queues of the player, its cache, the rate of the frames): each change dirtied it, and with
 * it the whole GUI pass of that frame was drawn again. Where the GUI is composited over the picture
 * from its FBO (native Dolby Vision, the HDR10/HLG composite, Dolby Vision rebuilt as HDR10), a frame
 * whose GUI is not dirty is composited from the FBO of the frame before and its GUI pass is left out
 * (CDVGuiReuse): on an AMD iGPU with the panel open, kodi.log of the 1.0 diagnostics had 0 to 129 of
 * 240 frames so (24 fps), at 11.3 ms of GPU time a frame with none and 6 to 7.7 ms with half of them.
 *
 * Its values come from the hades.* properties, which the window system publishes at most twice a second
 * (CWinSystemGbmGLESContext::PublishDVInfo()), and from Kodi's labels. Processed at most PERIOD_MS
 * apart, it shows the same values, each at most PERIOD_MS later, and its GUI pass is drawn at most
 * four times a second for it. It is processed at once when something is asked of it (a key, a message:
 * Now()), and in the frame after it, and in every frame while something of it moves by itself (busy: its
 * window opening or closing, a text that scrolls, a list on its way), so that what it shows moves as
 * before.
 *
 * Hades: in the frame after it too (SETTLES), as Kodi runs what a control does as it takes the focus in the
 * frame after the one that gives it (CGUIAction::EnableSendThreadMessageMode()), and keeps the answer of each
 * condition until the end of the frame (CGUIInfoManager::ResetCache()): what follows from a key (the page of
 * the tab, a row, a button) is seen in the next frame. With one frame alone it was seen PERIOD_MS later.
 *
 * Hades: and in every frame while a control of it animates, or is about to (Animates()): Kodi runs the
 * animation of a control only in the frames that process it, so that the animations of a skin's own panel
 * (a fade when a row shows or hides, a focus, a conditional one) would run at four frames a second.
 *
 * Only the thread of the GUI calls it. This header only decides and counts; a test builds it on the
 * host (tools/regress/kodi-host).
 */
class CPlayerInfoRefresh
{
public:
  //! at most four times a second while nothing is asked and nothing moves
  static constexpr unsigned int PERIOD_MS = 250;
  static constexpr unsigned int SETTLES = 2; //!< the frames that what was asked for takes to be seen whole

  //! something was asked of the panel: it is processed in the next frames (SETTLES)
  void Now() { m_now = SETTLES; }

  //! Whether the panel is processed in this frame (currentTime: the time of the frame, ms)
  bool Due(unsigned int currentTime, bool busy)
  {
    ++m_frames;
    if (!m_now && !busy && m_processed && currentTime >= m_last && currentTime - m_last < PERIOD_MS)
      return false;
    if (m_now)
      --m_now;
    m_processed = true;
    m_last = currentTime;
    ++m_done;
    return true;
  }

  //! the frames counted since Reset(), and those processed of them
  unsigned int Frames() const { return m_frames; }
  unsigned int Processed() const { return m_done; }

  //! the panel opens: its first frames are processed, and the counts begin again
  void Reset() { *this = CPlayerInfoRefresh(); }

  /*!
   * \brief Hades: whether a control of a group animates, or is about to (busy for Due())
   *
   * An animation of a control runs (types: every type of animation, Kodi's ANIMATION_TYPE but none), or a condition of
   * a control has changed since it was last processed, so that one starts as soon as it is (its visibility, the
   * condition of a conditional animation: Control::ConditionsChanged()). Only the controls that a processed frame
   * would process are looked at: those of a group that is shown, as Kodi processes them (a group that is not shown has
   * its own animations and conditions looked at, not those of its controls).
   * Group: Children() (pointers to Control); Control: IsAnimating(type), ConditionsChanged(), IsVisible(), IsGroup();
   * a control that IsGroup() is a Group (Kodi: CGUIControlGroup, CGUIControl).
   */
  template<typename Group, typename Control, typename Types>
  static bool Animates(const Group& group, const Types& types)
  {
    for (Control* control : group.Children())
    {
      if (!control)
        continue;
      for (const auto type : types)
        if (control->IsAnimating(type))
          return true;
      if (control->ConditionsChanged())
        return true;
      if (control->IsGroup() && control->IsVisible() &&
          Animates<Group, Control>(*static_cast<const Group*>(control), types))
        return true;
    }
    return false;
  }

private:
  unsigned int m_now = SETTLES;
  bool m_processed = false;
  unsigned int m_last = 0;
  unsigned int m_frames = 0;
  unsigned int m_done = 0;
};
