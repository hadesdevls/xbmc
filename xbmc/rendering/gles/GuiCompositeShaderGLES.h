/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/Shader.h"

#include <string>
#include <vector>

class CGuiCompositeShaderGLES : public Shaders::CGLSLShaderProgram
{
public:
  explicit CGuiCompositeShaderGLES(const std::string& prefix);
  ~CGuiCompositeShaderGLES() override;

  void SetProjection(const GLfloat* proj) { m_proj = proj; }

  //! Hades: the "transfer" of CreateLUTs() for the composite into SDR of BT.2020 primaries (not one
  //! of FFmpeg's: KODI::UTILS::SDRWIDE). Only where the shader converts exactly (IsExact()).
  static constexpr int SDR_BT2020 = -1;
  //! Hades: ... into SDR of DCI-P3 primaries with the white of D65 (an HDR picture mapped to SDR in that container:
  //! KODI::UTILS::SDRWIDE::Container::P3_D65)
  static constexpr int SDR_P3_D65 = -2;

  //! referenceWhite: GUI white in percent of the BT.2408 reference white (203 nits), 100 for Kodi's
  //! output. The new LUTs replace the ones in use only when all of them are created: after a
  //! failure the previous ones stay.
  //! Hades: gamma, the tone curve that makes the GUI's light (videoscreen.hadesguicurve): the exponent
  //! of a pure power (2.4: BT.1886 with its black at zero, as ITU-R BT.2408 maps SDR into HDR; 2.2), or
  //! 0, the sRGB EOTF of IEC 61966-2-1, Kodi's own. Any other value is refused (ValidGamma()).
  bool CreateLUTs(int colorTransfer, int referenceWhite = 100, float gamma = 0.0f);
  int GetReferenceWhite() const { return m_referenceWhite; }
  //! Hades: the tone curve of the LUTs in use (CreateLUTs()), and its name for the log
  float GetGamma() const { return m_gamma; }
  static bool ValidGamma(float gamma);
  static const char* CurveName(float gamma);
  //! Hades: the GUI white of the exact conversion to PQ (u_pqPeak, units of 10000 cd/m2), and whether
  //! the composite is to PQ (not HLG, not SDR): for the packer of native Dolby Vision output, which
  //! composites the GUI itself with the same arithmetic (dvbridge_render_set_gui_in_place())
  float GetPQPeak() const { return m_pqPeak; }
  bool IsPQ() const { return !m_sdrWide && m_ootfGamma <= 0.0f; }
  //! Hades: the composite is into SDR of BT.2020 primaries (CreateLUTs(SDR_BT2020)), or of DCI-P3 (SDR_P3_D65)
  bool IsSdrWide() const { return m_sdrWide; }
  //! Hades: ... into which: 1 BT.2020, 2 DCI-P3 (D65) (KODI::UTILS::SDRWIDE::Container); 0 none
  int GetSdrContainer() const { return m_sdrContainer; }
  //! Hades: the shader converts exactly, in highp (KODI_GUI_EXACT: it has u_pqPeak), not with the LUTs
  bool IsExact() const { return m_hPqPeak >= 0; }
  //! Hades: an SDR video expanded to HDR under the GUI, a choice that is not the most faithful
  //! (videoscreen.hadesdvsdrexpand): from the next Enable(), the luma of what is drawn into PQ goes up by the curve
  //! of dvbridge_brighter_code() (tools/dvbridge/dvbridge_gl_pack.h) whose knee, white and top are these 12-bit PQ
  //! codes, in floats (u_expand), its colour differences kept, never above top; top <= white: none
  //! (ClearExpansion(), the default: the GUI itself). Only where the shader converts exactly (CanExpand()).
  void SetExpansion(unsigned int knee, unsigned int white, unsigned int top);
  void ClearExpansion() { SetExpansion(0, 0, 0); }
  bool CanExpand() const { return m_hExpand >= 0; }

  GLint GetPosLoc() { return m_hPos; }
  GLint GetTexLoc() { return m_hTex; }

protected:
  void OnCompiledAndLinked() override;
  bool OnEnabled() override;

private:
  // One entry per RGBA8 input value; increase to match GUI bit depth.
  static constexpr int LUT_SIZE = 256;

  GLuint CreateLUTTexture(const std::vector<float>& data);
  static std::vector<float> GenerateDegammaLUT(float scale, float gamma);
  static std::vector<float> GeneratePQLUT(float sdrPeak);

  const GLfloat* m_proj{nullptr};
  int m_referenceWhite{100};

  GLuint m_lutDegammaTexId{0};
  GLuint m_lutTFTexId{0};
  float m_ootfGamma{0.0f};
  //! Hades: what the LUTs have baked in, for the exact conversion of the shader where it has highp
  //! (gles_gui_composite.frag, KODI_GUI_EXACT): the GUI white in PQ units (PQ), and against the
  //! reference white (HLG); taken with the LUTs, so that a failed rebuild keeps both
  float m_pqPeak{0.0203f};
  float m_hlgWhite{1.0f};
  //! Hades: the composite is into SDR of BT.2020 primaries (u_sdrWide)
  bool m_sdrWide{false};
  //! Hades: ... the container (u_sdrWide's value: 1 BT.2020, 2 DCI-P3 (D65))
  int m_sdrContainer{0};
  //! Hades: the tone curve the LUTs have baked in, for the shader's u_guiGamma (0: sRGB)
  float m_gamma{0.0f};

  GLint m_hPos{-1};
  GLint m_hTex{-1};
  GLint m_hSamp{-1};
  GLint m_hLutDegamma{-1};
  GLint m_hLutTF{-1};
  GLint m_hProj{-1};
  GLint m_hOotfGamma{-1};
  GLint m_hPqPeak{-1};
  GLint m_hHlgWhite{-1};
  GLint m_hSdrWide{-1};
  GLint m_hGuiGamma{-1};
  //! Hades: SetExpansion(), as PQ signals
  GLint m_hExpand{-1};
  float m_expand[3]{0.0f, 0.0f, 0.0f};
};
