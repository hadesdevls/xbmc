/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_gl.h"

#include <algorithm>
#include <vector>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: what an add-on draws (a visualisation, a screensaver, a game: what Kodi draws between
 *        CaptureStateBlock() and ApplyStateBlock()) where the GUI is drawn into an FBO, to be composited
 *        over the video (HDR10 or HLG passed through, SDR of a wide gamut, the menus in Dolby Vision:
 *        CWinSystemGbmGLESContext::BeginGuiComposite())
 *
 * Kodi binds the FBO for the GUI pass, and an add-on is asked to draw into what is bound, at the
 * viewport it is given. Some bind the window's framebuffer themselves: projectM at its default render
 * scale (libprojectM's RenderFrame() binds framebuffer 0), screensaver.shadertoy (RenderTo(..., 0)).
 * The window's buffer is cleared after the GUI pass (EndGuiComposite()) and the FBO composited over it
 * (CompositeGui()), so what such an add-on drew was lost, and the rest of the GUI of that frame with it
 * (drawn after it into the window's buffer, which the add-on left bound): the screen stayed black. And
 * a frame in which only an add-on drew counted no element of the GUI (GetGUIElementCount() counts
 * Kodi's textures, text and overlays), so its FBO was not composited at all.
 *
 * Begin(), before the add-on draws, where the GUI pass is drawing into the FBO: the framebuffers and the
 * viewport bound now, and what the FBO holds in that viewport copied into the window's framebuffers, so
 * that an add-on that draws there draws over the GUI as it would without the FBO. End(), after it:
 * where it left a window's framebuffer bound, the viewport it was given is carried from there into the
 * FBO, opaque (what the window shows of it where the GUI is not composited); the framebuffers and the
 * viewport of before are bound again. An add-on that draws into what is bound changes nothing of this
 * but the count; outside the GUI pass into the FBO nothing is done. Nested calls are kept apart; an
 * End() without its Begin() does nothing.
 */
class CAddonDraw
{
public:
  enum class Done
  {
    NONE, //!< not in the GUI pass into the FBO (or no Begin()): nothing done
    DRAWN, //!< it drew into what was bound
    RESTORED, //!< it left a framebuffer of its own bound: the ones of before bound again
    CARRIED, //!< it drew into the window's framebuffer: carried into the FBO
  };

  /*!
   * \param inPass the GUI pass is drawing into the FBO now
   * \param window the framebuffer that stands for the window (OutputFramebuffer()); 0 is one as well
   * \param width, height of the window's framebuffers and of the FBO
   */
  void Begin(bool inPass, GLuint window, GLint width, GLint height)
  {
    // (an add-on that never ends its draws: no more than a few kept)
    if (m_states.size() >= 8)
      m_states.erase(m_states.begin());
    State s;
    s.active = inPass && width > 0 && height > 0;
    if (s.active)
    {
      glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &s.draw);
      glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &s.read);
      glGetIntegerv(GL_VIEWPORT, s.viewport);
      // the FBO under the viewport into the window's framebuffers
      GLint r[4];
      if (Within(s.viewport, width, height, r) && s.draw != 0 && s.draw != static_cast<GLint>(window))
      {
        const State before = s;
        Copy(static_cast<GLuint>(s.draw), 0, r);
        if (window != 0)
          Copy(static_cast<GLuint>(s.draw), window, r);
        Bind(before);
      }
    }
    m_states.push_back(s);
  }

  Done End(bool inPass, GLuint window, GLint width, GLint height)
  {
    if (m_states.empty())
      return Done::NONE;
    const State s = m_states.back();
    m_states.pop_back();
    if (!s.active || !inPass)
      return Done::NONE;
    GLint draw = 0;
    GLint read = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    if (draw == s.draw && read == s.read)
      return Done::DRAWN;
    Done done = Done::RESTORED;
    GLint r[4];
    if (draw != s.draw && s.draw != 0 && s.draw != static_cast<GLint>(window) &&
        (draw == 0 || draw == static_cast<GLint>(window)) && Within(s.viewport, width, height, r))
    {
      Copy(static_cast<GLuint>(draw), static_cast<GLuint>(s.draw), r);
      Opaque(static_cast<GLuint>(s.draw), r);
      done = Done::CARRIED;
    }
    Bind(s);
    glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    return done;
  }

private:
  struct State
  {
    bool active{false};
    GLint draw{0};
    GLint read{0};
    GLint viewport[4]{};
  };

  //! the viewport cut to the framebuffers, as x0, y0, x1, y1; false where nothing is left
  static bool Within(const GLint viewport[4], GLint width, GLint height, GLint out[4])
  {
    out[0] = std::clamp(viewport[0], 0, width);
    out[1] = std::clamp(viewport[1], 0, height);
    out[2] = std::clamp(viewport[0] + viewport[2], 0, width);
    out[3] = std::clamp(viewport[1] + viewport[3], 0, height);
    return out[2] > out[0] && out[3] > out[1];
  }

  static void Bind(const State& s)
  {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(s.draw));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(s.read));
  }

  //! the rectangle from one framebuffer to the same place of another, all of its channels (no scissor
  //! test, which cuts a blit, nor a colour mask an add-on left)
  static void Copy(GLuint from, GLuint to, const GLint r[4])
  {
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean mask[4];
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
    glBlitFramebuffer(r[0], r[1], r[2], r[3], r[0], r[1], r[2], r[3], GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
    if (scissor)
      glEnable(GL_SCISSOR_TEST);
  }

  //! the alpha of the rectangle 1 (the window shows what it holds, whatever the alpha an add-on wrote)
  static void Opaque(GLuint fbo, const GLint r[4])
  {
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint box[4];
    GLboolean mask[4];
    GLfloat clear[4];
    glGetIntegerv(GL_SCISSOR_BOX, box);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glEnable(GL_SCISSOR_TEST);
    glScissor(r[0], r[1], r[2] - r[0], r[3] - r[1]);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glScissor(box[0], box[1], box[2], box[3]);
    if (!scissor)
      glDisable(GL_SCISSOR_TEST);
  }

  std::vector<State> m_states;
};

} // namespace KODI::WINDOWING::GBM
