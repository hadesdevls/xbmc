/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GuiCompositeShaderGLES.h"

#include "utils/log.h"

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <cmath>

namespace
{
// ST2084 (PQ) constants
constexpr float ST2084_m1 = 0.1593017578125f; // 2610/16384
constexpr float ST2084_m2 = 78.84375f; // 2523/4096 * 128
constexpr float ST2084_c1 = 0.8359375f; // 3424/4096
constexpr float ST2084_c2 = 18.8515625f; // 2413/4096 * 32
constexpr float ST2084_c3 = 18.6875f; // 2392/4096 * 32

float ForwardPQ(float L)
{
  float Lm1 = std::pow(L, ST2084_m1);
  return std::pow((ST2084_c1 + ST2084_c2 * Lm1) / (1.0f + ST2084_c3 * Lm1), ST2084_m2);
}

// IEC 61966-2-1 sRGB EOTF.
float SRGBToLinear(float v)
{
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

// Hades: the light of a GUI value by its tone curve, as the shader's guiToLinear(): a pure power of
// gamma, or the sRGB EOTF where gamma is 0
float GuiToLinear(float v, float gamma)
{
  return gamma > 0.0f ? std::pow(v, gamma) : SRGBToLinear(v);
}

} // namespace

bool CGuiCompositeShaderGLES::ValidGamma(float gamma)
{
  return gamma == 0.0f || (gamma >= 1.0f && gamma <= 3.0f);
}

const char* CGuiCompositeShaderGLES::CurveName(float gamma)
{
  if (gamma == 0.0f)
    return "sRGB (the EOTF of IEC 61966-2-1, as Kodi has it)";
  if (gamma == 2.4f)
    return "BT.1886 (a 2.4 power, black at zero, as ITU-R BT.2408 maps SDR into HDR)";
  if (gamma == 2.2f)
    return "gamma 2.2 (a 2.2 power)";
  return "a pure power";
}

CGuiCompositeShaderGLES::CGuiCompositeShaderGLES(const std::string& prefix)
{
  VertexShader()->LoadSource("gles_gui_composite.vert", prefix);
  PixelShader()->LoadSource("gles_gui_composite.frag", prefix);
}

CGuiCompositeShaderGLES::~CGuiCompositeShaderGLES()
{
  if (m_lutDegammaTexId)
    glDeleteTextures(1, &m_lutDegammaTexId);
  if (m_lutTFTexId)
    glDeleteTextures(1, &m_lutTFTexId);
}

void CGuiCompositeShaderGLES::OnCompiledAndLinked()
{
  m_hPos = glGetAttribLocation(ProgramHandle(), "a_pos");
  m_hTex = glGetAttribLocation(ProgramHandle(), "a_tex");
  m_hSamp = glGetUniformLocation(ProgramHandle(), "u_samp");
  m_hLutDegamma = glGetUniformLocation(ProgramHandle(), "u_lutDegamma");
  m_hLutTF = glGetUniformLocation(ProgramHandle(), "u_lutTF");
  m_hProj = glGetUniformLocation(ProgramHandle(), "u_proj");
  m_hOotfGamma = glGetUniformLocation(ProgramHandle(), "u_ootfGamma");
  // Hades: (-1 where the shader converts with the LUTs: no highp)
  m_hPqPeak = glGetUniformLocation(ProgramHandle(), "u_pqPeak");
  m_hHlgWhite = glGetUniformLocation(ProgramHandle(), "u_hlgWhite");
  m_hSdrWide = glGetUniformLocation(ProgramHandle(), "u_sdrWide");
  m_hGuiGamma = glGetUniformLocation(ProgramHandle(), "u_guiGamma");
  m_hExpand = glGetUniformLocation(ProgramHandle(), "u_expand");
  glUseProgram(ProgramHandle());
  glUniform1i(m_hSamp, 0);
  glUniform1i(m_hLutDegamma, 1);
  glUniform1i(m_hLutTF, 2);
  glUseProgram(0);
}

bool CGuiCompositeShaderGLES::OnEnabled()
{
  if (m_proj)
    glUniformMatrix4fv(m_hProj, 1, GL_FALSE, m_proj);

  glUniform1f(m_hOotfGamma, m_ootfGamma);
  if (m_hPqPeak >= 0)
    glUniform1f(m_hPqPeak, m_pqPeak);
  if (m_hHlgWhite >= 0)
    glUniform1f(m_hHlgWhite, m_hlgWhite);
  if (m_hSdrWide >= 0)
    glUniform1f(m_hSdrWide, static_cast<float>(m_sdrContainer));
  if (m_hGuiGamma >= 0)
    glUniform1f(m_hGuiGamma, m_gamma);
  if (m_hExpand >= 0)
    glUniform3f(m_hExpand, m_expand[0], m_expand[1], m_expand[2]);

  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, m_lutDegammaTexId);
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, m_lutTFTexId);
  glActiveTexture(GL_TEXTURE0);

  return true;
}

GLuint CGuiCompositeShaderGLES::CreateLUTTexture(const std::vector<float>& data)
{
  while (glGetError() != GL_NO_ERROR)
  {
  }

  GLuint texId;
  glGenTextures(1, &texId);
  glBindTexture(GL_TEXTURE_2D, texId);

  // Prefer GL_R16F (GLES 3.0 core) over GL_LUMINANCE + GL_FLOAT (GLES 2.0).
  // The GLES 3.0 spec tightens format validation for unsized internal formats,
  // and some drivers (e.g. V3D on RPi5) silently reject GL_LUMINANCE + GL_FLOAT
  // despite advertising OES_texture_float. GL_R16F avoids this by using a sized
  // format with well-defined behavior. Half-float precision is sufficient for
  // a 1024-entry LUT.
  bool uploaded = false;
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, data.size(), 1, 0, GL_RED, GL_FLOAT, data.data());
  if (glGetError() == GL_NO_ERROR)
  {
    uploaded = true;
  }
  else
  {
    while (glGetError() != GL_NO_ERROR)
    {
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, data.size(), 1, 0, GL_LUMINANCE, GL_FLOAT,
                 data.data());
    if (glGetError() == GL_NO_ERROR)
      uploaded = true;
    else
      CLog::Log(LOGERROR,
                "CGuiCompositeShaderGLES::CreateLUTTexture - failed to create {} entry "
                "LUT texture (GL_R16F and GL_LUMINANCE+GL_FLOAT both failed)",
                data.size());
  }

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, 0);

  if (!uploaded)
  {
    glDeleteTextures(1, &texId);
    return 0;
  }
  return texId;
}

std::vector<float> CGuiCompositeShaderGLES::GenerateDegammaLUT(float scale, float gamma)
{
  std::vector<float> lut(LUT_SIZE);
  for (int i = 0; i < LUT_SIZE; i++)
  {
    float x = static_cast<float>(i) / (LUT_SIZE - 1);
    lut[i] = GuiToLinear(x, gamma);
    if (scale != 1.0f)
      lut[i] *= scale;
  }
  return lut;
}

std::vector<float> CGuiCompositeShaderGLES::GeneratePQLUT(float sdrPeak)
{
  // PQ is display-referred (absolute luminance). sdrPeak is in PQ-normalized
  // units (nits / 10000), e.g. 203 nits = 0.0203. The LUT maps the full [0,1]
  // texture coordinate range to ForwardPQ([0, sdrPeak]), giving full LUT
  // resolution across the actual SDR luminance range.
  std::vector<float> lut(LUT_SIZE);
  for (int i = 0; i < LUT_SIZE; i++)
  {
    float L = static_cast<float>(i) / (LUT_SIZE - 1) * sdrPeak;
    lut[i] = ForwardPQ(L);
  }
  return lut;
}

void CGuiCompositeShaderGLES::SetExpansion(unsigned int knee, unsigned int white, unsigned int top)
{
  m_expand[0] = static_cast<float>(knee) / 4095.0f;
  m_expand[1] = static_cast<float>(white) / 4095.0f;
  m_expand[2] = static_cast<float>(top) / 4095.0f;
}

bool CGuiCompositeShaderGLES::CreateLUTs(int colorTransfer, int referenceWhite, float gamma)
{
  // GUI white relative to the BT.2408 reference white (203 nits); 1.0 gives Kodi's LUTs bit for bit
  // (with the sRGB curve, gamma 0)
  const float white = static_cast<float>(referenceWhite) / 100.0f;
  if (!ValidGamma(gamma))
  {
    CLog::Log(LOGERROR, "CGuiCompositeShaderGLES::CreateLUTs - unsupported tone curve {}", gamma);
    return false;
  }

  // The new LUTs are created aside and replace the ones in use only when all of them exist, so
  // that a failed rebuild during compositing keeps a working GUI.
  GLuint degamma = 0;
  GLuint tf = 0;
  float ootfGamma = 0.0f;
  float pqPeak = 203.0f * white / 10000.0f;
  float hlgWhite = 1.0f;
  const bool sdrWide = colorTransfer == SDR_BT2020 || colorTransfer == SDR_P3_D65;
  const int sdrContainer = colorTransfer == SDR_P3_D65 ? 2 : sdrWide ? 1 : 0;
  const char* const sdrName = colorTransfer == SDR_P3_D65 ? "DCI-P3 (D65)" : "BT.2020";
  if (sdrWide)
  {
    // Hades: SDR of BT.2020 primaries (or of DCI-P3): the shader converts the GUI itself, with no LUTs and no
    // GUI white (that of SDR is the code of white); only where it converts in highp (KODI_GUI_EXACT)
    if (!IsExact())
    {
      CLog::Log(LOGERROR,
                "CGuiCompositeShaderGLES::CreateLUTs - SDR in {} needs highp in "
                "fragment shaders, which this GPU has not",
                sdrName);
      return false;
    }
    CLog::Log(LOGDEBUG,
              "CGuiCompositeShaderGLES::CreateLUTs - SDR in {} (ITU-R BT.2087 "
              "case #1, the EOTF of ITU-R BT.1886)",
              sdrName);
  }
  else if (colorTransfer == AVCOL_TRC_SMPTE2084)
  {
    // PQ is absolute: the TF LUT covers [0, white * 203 nits]
    degamma = CreateLUTTexture(GenerateDegammaLUT(1.0f, gamma));
    if (!degamma)
    {
      CLog::Log(LOGERROR, "CGuiCompositeShaderGLES::CreateLUTs - failed to create degamma LUT");
      return false;
    }
    tf = CreateLUTTexture(GeneratePQLUT(203.0f * white / 10000.0f));
    if (!tf)
    {
      CLog::Log(LOGERROR, "CGuiCompositeShaderGLES::CreateLUTs - failed to create PQ LUT");
      glDeleteTextures(1, &degamma);
      return false;
    }
    CLog::Log(LOGDEBUG,
              "CGuiCompositeShaderGLES::CreateLUTs - created PQ LUT ({} entries), GUI white "
              "{:.0f} nits, tone curve {}",
              LUT_SIZE, 203.0f * white, CurveName(gamma));
  }
  else if (colorTransfer == AVCOL_TRC_ARIB_STD_B67)
  {
    // HLG: no TF LUT needed, shader computes OETF + inverse OOTF directly.
    // BT.2100: gamma = 1.2 + 0.42 * log10(Lw/1000). For 1000-nit ref: 1.2.
    // HLG is relative to its 1000-nit reference display, where the shader puts linear 1.0 at
    // 203 nits: the linear GUI light itself is scaled.
    degamma = CreateLUTTexture(GenerateDegammaLUT(white, gamma));
    hlgWhite = white;
    if (!degamma)
    {
      CLog::Log(LOGERROR, "CGuiCompositeShaderGLES::CreateLUTs - failed to create degamma LUT");
      return false;
    }
    ootfGamma = 1.2f;
    CLog::Log(LOGDEBUG,
              "CGuiCompositeShaderGLES::CreateLUTs - HLG mode (gamma {}), GUI white {:.0f} nits "
              "on the 1000-nit reference display, tone curve {}",
              ootfGamma, 203.0f * white, CurveName(gamma));
  }
  else
  {
    CLog::Log(LOGERROR, "CGuiCompositeShaderGLES::CreateLUTs - unsupported transfer function {}",
              colorTransfer);
    return false;
  }

  if (m_lutDegammaTexId)
    glDeleteTextures(1, &m_lutDegammaTexId);
  if (m_lutTFTexId)
    glDeleteTextures(1, &m_lutTFTexId);
  m_lutDegammaTexId = degamma;
  m_lutTFTexId = tf;
  m_ootfGamma = ootfGamma;
  m_pqPeak = pqPeak;
  m_hlgWhite = hlgWhite;
  m_sdrWide = sdrWide;
  m_sdrContainer = sdrContainer;
  m_referenceWhite = referenceWhite;
  m_gamma = gamma;
  return true;
}
