#version 100

#if defined(GL_FRAGMENT_PRECISION_HIGH)
// Hades: the video at full precision where the GPU has it. A mediump float, and what a lowp or mediump
// sampler returns, may be a 16-bit float (Mesa makes them so on radeonsi from GCN 3 on, on llvmpipe and on
// zink over a Vulkan driver with 16-bit floats), whose 11 bits leave codes of a 10-bit picture one off
precision highp float;
precision highp sampler2D;
#else
precision mediump float;
#endif

uniform sampler2D img;
varying vec2 cord;

void main()
{
  gl_FragColor = texture2D(img, cord);
#if defined(KODI_CLAMP_OUTPUT)
  gl_FragColor = clamp(gl_FragColor, 0.0, 1.0);
#endif
}