/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <array>
#include <cmath>

namespace KODI
{
namespace UTILS
{
namespace SDRWIDE
{

/*!
 * \brief Hades: an SDR video whose primaries are BT.2020 sent in BT.2020 as it is
 *        (videoscreen.hadessdrbt2020, off by default)
 *
 * Without HDR passed through, Kodi's renderer draws every picture in BT.709: an SDR video of
 * BT.2020 primaries (a few Ultra HD Blu-rays, some streams) is converted, and its colours outside
 * BT.709 are clipped (CLinuxRendererGLES::LoadShaders(); the display is told BT.709,
 * KODI::UTILS::DrawnColorSpace()). To send it as it is, the display must be told BT.2020 (the
 * Colorspace property of the connector, BT2020_RGB in the AVI InfoFrame: only where the EDID
 * declares BT2020_RGB and the driver offers it), and whatever is drawn over the picture must be in
 * BT.2020 too: Kodi's GUI and its subtitles are made in sRGB, of BT.709 primaries, and taken as
 * BT.2020 they would be shown too saturated (a yellow subtitle drawn towards green). So the GUI is
 * drawn into the FBO of the GUI composite and converted over the picture by the composite
 * (gles_gui_composite.frag, its SDR mode), as it is for HDR.
 *
 * The conversion is that of ITU-R BT.2087 case #1, made to keep the colours that a BT.709 display
 * shows on a BT.2020 display: the non-linear signal to linear light by the reference EOTF of ITU-R
 * BT.1886 (L_B = 0: E = E'^2.40), the BT.709 to BT.2020 matrix in linear light, and back by its
 * inverse. An SDR display applies its own EOTF to both, so what it shows of the GUI is what it
 * showed in BT.709. Grey stays grey (the rows of the matrix sum to 1): white, black and every grey
 * of the GUI are the codes they are without the setting. The GUI is mixed over the picture as Kodi
 * mixes it in SDR, in the non-linear signal by its coverage: the FBO holds the GUI's colour
 * premultiplied by its coverage (the blend functions of the GUI: CGUITextureGLES::DrawQuad(),
 * CGUIFontTTFGLES), which is divided out, converted and mixed (not the squared alpha that the
 * composite into PQ and HLG uses).
 *
 * Hades: the same is done for an HDR picture mapped to SDR (by the bridge or by Kodi's own tone mapping), sent in the
 * container that videoscreen.hadessdrhdrgamut asks for: BT.2020 or DCI-P3 with the white of D65 (Container), for a
 * projector or a TV that takes SDR in a wider gamut. The picture is mapped into that container; the GUI is converted
 * into it by the same conversion with the matrix of that container (BT.709 to DCI-P3 (D65) in linear light, made from
 * the CIE xy of SMPTE EG 432-1 and BT.709 as BT.2087's is from BT.709 and BT.2020); and the display is told it
 * (BT2020_RGB, or DCI-P3_RGB_D65: DCI-P3 RGB (D65) of CTA-861, which the CTA colorimetry data block declares by its
 * bit of SMPTE ST 2113 RGB, "DCI-P3" before CTA-861-H).
 *
 * Hades: and any SDR video, in the container that videoscreen.hadessdrgamut asks for (BT.2020; off, BT.709, by
 * default), for a projector or a TV set to take SDR in BT.2020 that would otherwise switch its picture mode between an
 * SDR video and HDR mapped to SDR in BT.2020. Kodi's shaders draw the video into that container (CConvertMatrix's
 * destination): its colours placed as they are inside it, by the same conversion as the GUI's (ITU-R BT.2087 case
 * #1, ConversionAloneGamma()), so that the display shows the same picture; the GUI is converted over it and the display
 * told BT.2020, as above. Only the signal changes: no colour is made more saturated.
 */

//! Hades: the container of an SDR signal: BT.709 as Kodi sends every SDR picture, or a wider one
enum class Container
{
  BT709 = 0,
  BT2020 = 1,
  P3_D65 = 2, //!< DCI-P3 primaries with the white of D65 (SMPTE EG 432-1)
};

//! The container that a value of videoscreen.hadessdrhdrgamut asks for (any other value: BT.709)
constexpr Container ContainerOfSetting(int value)
{
  return value == 1 ? Container::BT2020 : value == 2 ? Container::P3_D65 : Container::BT709;
}

constexpr const char* ContainerName(Container container)
{
  switch (container)
  {
    case Container::BT2020:
      return "BT.2020";
    case Container::P3_D65:
      return "DCI-P3 (D65)";
    default:
      return "BT.709";
  }
}

//! The primaries that Kodi's own shaders draw an SDR picture into for a container (CConvertMatrix's destination)
constexpr AVColorPrimaries Primaries(Container container)
{
  return container == Container::BT2020   ? AVCOL_PRI_BT2020
         : container == Container::P3_D65 ? AVCOL_PRI_SMPTE432
                                          : AVCOL_PRI_BT709;
}

//! ITU-R BT.2087: BT.709 to BT.2020 in linear light, by rows of BT.2020's R, G and B (the same
//! numbers as gles_gui_composite.frag, which has them by columns)
constexpr std::array<std::array<double, 3>, 3> BT709_TO_BT2020{{
    {0.627403896, 0.329283038, 0.043313066},
    {0.069097289, 0.919540395, 0.011362316},
    {0.016391439, 0.088013308, 0.895595253},
}};

//! Hades: BT.709 to DCI-P3 with the white of D65 in linear light, by rows of DCI-P3's R, G and B (the same numbers as
//! gles_gui_composite.frag, which has them by columns): from the CIE xy of SMPTE EG 432-1 (red 0.680, 0.320; green
//! 0.265, 0.690; blue 0.150, 0.060) and of BT.709, the white of D65 (0.3127, 0.3290) for both. BT.709's blue is
//! DCI-P3's: the third column is 0, 0 and its own.
constexpr std::array<std::array<double, 3>, 3> BT709_TO_P3_D65{{
    {0.822461969, 0.177538031, 0.0},
    {0.033194199, 0.966805801, 0.0},
    {0.017082631, 0.072397441, 0.910519929},
}};

//! The matrix of a container (BT.709: none to apply, the identity)
inline const std::array<std::array<double, 3>, 3>& Matrix(Container container)
{
  static constexpr std::array<std::array<double, 3>, 3> identity{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
  return container == Container::BT2020   ? BT709_TO_BT2020
         : container == Container::P3_D65 ? BT709_TO_P3_D65
                                          : identity;
}

//! The exponent of the reference EOTF of ITU-R BT.1886 with a black of 0 (BT.2087 case #1)
constexpr double BT1886_GAMMA = 2.40;

//! A colour of the GUI (the non-linear signal of BT.709, 0 to 1) in a container, as the SDR mode of
//! the composite converts it
inline std::array<double, 3> ToContainer(const std::array<double, 3>& colour, Container container)
{
  const auto& m = Matrix(container);
  std::array<double, 3> linear{};
  for (int i = 0; i < 3; ++i)
    linear[i] = std::pow(std::clamp(colour[i], 0.0, 1.0), BT1886_GAMMA);
  std::array<double, 3> out{};
  for (int r = 0; r < 3; ++r)
  {
    double v = 0.0;
    for (int c = 0; c < 3; ++c)
      v += m[r][c] * linear[c];
    out[r] = std::pow(std::max(v, 0.0), 1.0 / BT1886_GAMMA);
  }
  return out;
}

//! ... in BT.2020
inline std::array<double, 3> ToBt2020(const std::array<double, 3>& colour)
{
  return ToContainer(colour, Container::BT2020);
}

//! A pixel of the SDR mode of the composite: the FBO's colour (premultiplied by its coverage) and
//! coverage, over the picture's pixel; all of them the non-linear signal, 0 to 1. A coverage of 0
//! leaves the picture (the composite discards such a pixel). (Hades: into the container given,
//! BT.2020 where none is.)
inline std::array<double, 3> Composite(const std::array<double, 3>& premultiplied,
                                       double coverage,
                                       const std::array<double, 3>& picture,
                                       Container container = Container::BT2020)
{
  if (coverage <= 0.0)
    return picture;
  std::array<double, 3> colour{};
  for (int i = 0; i < 3; ++i)
    colour[i] = std::clamp(premultiplied[i] / coverage, 0.0, 1.0);
  const std::array<double, 3> wide = ToContainer(colour, container);
  std::array<double, 3> out{};
  for (int i = 0; i < 3; ++i)
    out[i] = wide[i] * coverage + picture[i] * (1.0 - coverage);
  return out;
}

//! Whether the setting is about a picture: SDR (not PQ, not HLG) of BT.2020 primaries
constexpr bool Candidate(int primaries, int transfer)
{
  return primaries == AVCOL_PRI_BT2020 && transfer != AVCOL_TRC_SMPTE2084 &&
         transfer != AVCOL_TRC_ARIB_STD_B67;
}

//! Hades: whether the setting of HDR mapped to SDR (videoscreen.hadessdrhdrgamut) is about a picture: PQ or HLG
constexpr bool MappedCandidate(int transfer)
{
  return transfer == AVCOL_TRC_SMPTE2084 || transfer == AVCOL_TRC_ARIB_STD_B67;
}

//! Hades: whether the setting of SDR videos (videoscreen.hadessdrgamut) is about a picture: an SDR one, whatever its
//! primaries (neither PQ nor HLG)
constexpr bool PlainCandidate(int transfer)
{
  return !MappedCandidate(transfer);
}

//! Hades: the container that a value of videoscreen.hadessdrgamut asks for: BT.2020 (1), or BT.709 (any other value)
constexpr Container PlainContainerOfSetting(int value)
{
  return value == 1 ? Container::BT2020 : Container::BT709;
}

/*!
 * \brief Hades: the exponent that Kodi's shaders take the signal to linear light with, and back, where they convert
 *        the primaries of an SDR picture without tone mapping (YUV2RGBShaderGLES: its conversion alone)
 *
 * Into BT.2020 or DCI-P3 (D65), a wide container of an SDR output: the reference EOTF of BT.1886 on both sides
 * (BT1886_GAMMA, ITU-R BT.2087 case #1), the conversion that the GUI composited over the picture is made by
 * (ToContainer()), so that the video and the GUI keep the colours that a BT.709 display shows. Anything else: the
 * exponent that CConvertMatrix gives the source, as before (2.2 for BT.709 and BT.601, 2.4 for BT.2020).
 */
constexpr double ConversionAloneGamma(int dstPrimaries, double sourceGamma)
{
  return dstPrimaries == AVCOL_PRI_BT2020 || dstPrimaries == AVCOL_PRI_SMPTE432 ? BT1886_GAMMA : sourceGamma;
}

//! Why such a picture is drawn in BT.709, as without the setting
enum class Why
{
  NONE, //!< it goes out in BT.2020 (Hades: or in the container asked for)
  SETTING, //!< the setting is off
  DOLBY_VISION, //!< native Dolby Vision output, or its menus, hold the output
  STEREO, //!< a 3D output that puts both eyes into one picture (Hades: anaglyph, interlaced, checkerboard)
  DISPLAY, //!< the EDID does not declare BT2020_RGB
  DRIVER, //!< the connector has no Colorspace property with BT2020_RGB
  DISPLAY_P3, //!< Hades: the EDID does not declare DCI-P3 RGB (SMPTE ST 2113 RGB)
  DRIVER_P3, //!< Hades: the connector has no Colorspace property with DCI-P3_RGB_D65
};

//! What the window system knows when a renderer asks for it
struct Facts
{
  //! videoscreen.hadessdrbt2020 (Hades: or, for an HDR picture mapped to SDR, that
  //! videoscreen.hadessdrhdrgamut asks for a container wider than BT.709)
  bool setting = false;
  //! Hades: an HDR picture mapped to SDR (videoscreen.hadessdrhdrgamut), not an SDR video of BT.2020
  bool mapped = false;
  //! Hades: the container asked for (an SDR video of BT.2020: BT.2020)
  Container container = Container::BT2020;
  bool displayP3 = false; //!< Hades: the EDID declares DCI-P3 RGB (SMPTE ST 2113 RGB)
  bool driverP3 = false; //!< Hades: the connector has Colorspace, with the value DCI-P3_RGB_D65
  //! advancedsettings.xml <video><sdrbt2020test>: for a test where the display or the driver
  //! cannot take it (a virtual GPU): neither is asked, and the display is told nothing
  bool test = false;
  bool display = false; //!< the EDID declares BT2020_RGB (its CTA colorimetry data block)
  bool driver = false; //!< the connector has Colorspace, with the value BT2020_RGB
  bool nativeDV = false; //!< native Dolby Vision output, or its menus, hold the output
  //! the output is in a 3D mode that puts both eyes into one picture (Hades: anaglyph, interlaced, checkerboard;
  //! the eyes split side by side or one above the other, as a 2D picture: KODI::UTILS::STEREO3D::MixesEyes())
  bool stereo = false;
};

constexpr Why Check(const Facts& f)
{
  if (!f.setting || f.container == Container::BT709)
    return Why::SETTING;
  if (f.nativeDV)
    return Why::DOLBY_VISION;
  if (f.stereo)
    return Why::STEREO;
  if (f.test)
    return Why::NONE;
  const bool p3 = f.container == Container::P3_D65;
  if (!(p3 ? f.displayP3 : f.display))
    return p3 ? Why::DISPLAY_P3 : Why::DISPLAY;
  if (!(p3 ? f.driverP3 : f.driver))
    return p3 ? Why::DRIVER_P3 : Why::DRIVER;
  return Why::NONE;
}

constexpr const char* Text(Why why, bool mapped = false)
{
  switch (why)
  {
    case Why::NONE:
      return mapped ? "it goes out in the container asked for" : "it goes out in BT.2020";
    case Why::SETTING:
      return mapped ? "the setting \"SDR output gamut when HDR is mapped to SDR\" is BT.709 "
                      "(videoscreen.hadessdrhdrgamut)"
                    : "the setting \"Keep the wide colours of SDR videos (BT.2020)\" is off "
                      "(videoscreen.hadessdrbt2020)";
    case Why::DOLBY_VISION:
      return "native Dolby Vision output holds the output";
    case Why::STEREO:
      return "the output is in a 3D mode that puts both eyes into one picture (anaglyph, "
             "interlaced or checkerboard)";
    case Why::DISPLAY:
      return "the display does not declare BT.2020 RGB in its EDID (CTA colorimetry data block)";
    case Why::DRIVER:
      return "the driver offers no BT2020_RGB for the Colorspace of this connector";
    case Why::DISPLAY_P3:
      return "the display does not declare DCI-P3 RGB in its EDID (CTA colorimetry data block, "
             "SMPTE ST 2113 RGB)";
    case Why::DRIVER_P3:
      return "the driver offers no DCI-P3_RGB_D65 for the Colorspace of this connector";
  }
  return "unknown";
}

} // namespace SDRWIDE
} // namespace UTILS
} // namespace KODI
