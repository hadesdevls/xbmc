/*
 *      Copyright (C) 2010-2013 Team XBMC
 *      http://xbmc.org
 *
 *  This Program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2, or (at your option)
 *  any later version.
 *
 *  This Program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with XBMC; see the file COPYING.  If not, see
 *  <http://www.gnu.org/licenses/>.
 *
 */

#version 100

#extension GL_OES_EGL_image_external : require

#if defined(GL_FRAGMENT_PRECISION_HIGH)
// Hades: the video at full precision where the GPU has it. A mediump float, and what a lowp or mediump
// sampler returns, may be a 16-bit float (Mesa makes them so on radeonsi from GCN 3 on, on llvmpipe and on
// zink over a Vulkan driver with 16-bit floats), whose 11 bits leave codes of a 10-bit picture one off
precision highp float;
uniform highp samplerExternalOES m_samp0;
#else
precision mediump float;
uniform samplerExternalOES m_samp0;
#endif
varying vec4 m_cord0;

uniform float m_brightness;
uniform float m_contrast;

void main ()
{
  vec4 rgb;

  rgb = texture2D(m_samp0, m_cord0.xy);
  rgb *= m_contrast;
  rgb += m_brightness;

  // Hades: the same value on a fixed-point output, which clamps what is written to it. A
  // floating-point one (the half-float output of nvidia-drm) keeps what is outside [0, 1], and
  // this shader is built before the output of a video is known.
  gl_FragColor = clamp(rgb, 0.0, 1.0);
}
