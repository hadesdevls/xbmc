/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CDVDStreamInfo;
class VideoPicture;

namespace KODI::SETTINGS::PROFILES::COMPARE
{
enum class Route;
}

namespace DVBRIDGE
{
// Keep software metadata probes and ordinary HDR/SDR playback on Kodi's path.
constexpr bool Eligible(bool standardDVDisplay,
                        bool transportAvailable,
                        bool dolbySource,
                        bool softwareProbe,
                        bool interlaced,
                        bool stereo,
                        bool fitsRaster = true)
{
  return standardDVDisplay && transportAvailable && dolbySource && !softwareProbe && !interlaced &&
         !stereo && fitsRaster;
}

//! Hades: the largest picture the bridge takes in (tools/dvbridge/dvbridge_limits.h): a source
//! larger
//! than the 3840x2160 raster of the transport is scaled down to its place on it (a 4096-wide cinema
//! picture, a surface of the decoder's pool at most 4096x2304)
constexpr int SOURCE_MAX_WIDTH = 4096;
constexpr int SOURCE_MAX_HEIGHT = 2304;

/*!
 * \brief Hades: whether a picture of this size can go out natively: the transport is the
 *        3840x2160 raster, and the bridge imports a picture only up to that size
 *        (dvbridge_prepare_why(), dvbridge_gl_frame_import(), the import of the layers)
 *
 * A picture wider or taller than that (a 4096x2160 cinema video) was taken as eligible, since the
 * size was not looked at: the display entered Dolby Vision, the bridge refused every picture, and
 * Kodi gave native output up after two seconds of them, with a second change of the display mode,
 * and a profile 5 picture then came out as its base layer, in the wrong colours. This is decided
 * when the video opens, as it must be, with the size the stream says (0: not said yet, which is
 * not a reason). The pictures themselves are checked again (VideoPicture).
 */
constexpr bool SourceFitsRaster(int width, int height)
{
  return width <= SOURCE_MAX_WIDTH && height <= SOURCE_MAX_HEIGHT;
}

/*!
 * \brief Hades: whether the Dolby Vision metadata that FFmpeg attached to a picture may be that
 *        of an earlier picture, because the access unit of this one carried none
 * \param hevc the stream is HEVC
 * \param codedRpu the picture also came with its RPU as coded (AV_FRAME_DATA_DOVI_RPU_BUFFER),
 *        one that FFmpeg read (CodedRpuRead())
 *
 * FFmpeg's HEVC decoder attaches the last RPU it parsed to every picture, and the RPU as coded
 * only to the picture whose access unit carried one. Its AV1 decoders attach what they parsed
 * from the metadata OBU of the picture's own temporal unit and nothing to a picture without
 * one, and no decoder but the HEVC one attaches the RPU as coded: there the metadata of a
 * picture is its own. (But for a payload of a kind that FFmpeg does not parse: either decoder
 * then attaches what it has from before, the HEVC one with the RPU as coded, which
 * CodedRpuRead() tells apart.)
 */
constexpr bool RpuRepeated(bool hevc, bool codedRpu)
{
  return hevc && !codedRpu;
}

/*!
 * \brief Hades: the pictures in a row with their own Dolby Vision metadata after which a stream that
 *        went to the ordinary output because its metadata went missing returns to native output
 *        (or to the reconstruction)
 * \param back the count of the stream: first, twice as many each time it left again
 * \param first the count of a first return
 * \param afterReset no return since a reset (a seek) that found the stream on the ordinary output
 *
 * After a seek the first return asks for no more than a first return of the stream does: the stretch
 * whose metadata came and went is another part of the video, and the doubled count (up to a minute
 * of film) took the metadata of the part played now away. A stream whose metadata go on coming and
 * going after the seek leaves again with its count of before, doubled, as in continuous playback.
 */
constexpr unsigned int RpuBackNeeded(unsigned int back, unsigned int first, bool afterReset)
{
  return afterReset && first < back ? first : back;
}

/*!
 * \brief Hades: whether FFmpeg read the RPU that came with a picture as coded
 *        (AV_FRAME_DATA_DOVI_RPU_BUFFER: the RPU of an HEVC access unit, after its NAL header)
 *
 * Its parser reads an RPU of type 2 after the prefix 25 of an RPU in a NAL unit, the only type
 * that Dolby Vision defines (ff_dovi_rpu_parse()). An RPU of another type it passes over with a
 * warning and no error, so the HEVC decoder attaches it as coded with the metadata of the last
 * RPU it read: those are not the picture's own, as for an access unit without an RPU, and the
 * picture counts as one without (RpuRepeated()). Otherwise new bytes went with old metadata, and
 * a stream of such RPUs kept the metadata of one scene on native output without end. The module
 * of the enhancement layer reads it so too (dvbridge_rpu_nlq_read(): DVBRIDGE_RPU_NONE). The two
 * bytes read here hold no emulation prevention byte: the one before them is not 0.
 */
constexpr bool CodedRpuRead(const uint8_t* rpu, size_t size)
{
  return rpu != nullptr && size >= 2 && rpu[0] == 25 && (rpu[1] >> 2) == 2;
}

/*!
 * \brief Hades: whether the pictures of a Dolby Vision stream that the processor decodes (VAAPI
 *        does not: a graphics card without hardware decoding of the codec, such as AV1 on RTX 20
 *        and GTX 16, AMD Renoir and Cezanne or Intel before Tiger Lake, or VAAPI turned off) go to
 *        the Dolby Vision bridge, for native output and for the reconstruction as HDR10 or SDR
 *
 * They go from the planes that Kodi's own renderer uploads (CLinuxRendererGLES): 10-bit 4:2:0 in
 * three 16-bit textures as the decoder gave them, which the bridge imports as DVBRIDGE_YUV420P10.
 * The composer of ETSI GS CCM 001 reads every sample as the integer code it holds (texelFetch,
 * rounded): the same codes as from the P010 surface of VAAPI, so the same reconstruction (measured
 * with the software bridge: the same bytes on every way). Single-layer Dolby Vision only:
 * profiles 5 and 8 (HEVC) and 10 (AV1), without an enhancement layer. A stream of profile 7 has
 * one, which needs VAAPI and is not decoded with a base layer that the processor decodes: it
 * plays as before. And only with the stream's own RPU: HDR10 measured as Dolby Vision and HDR10+
 * sent as it are measured on VAAPI surfaces.
 * \param profile, enhancementLayer the stream's Dolby Vision configuration (dv_profile,
 *        el_present_flag); \param ownMetadata its RPU is its own
 */
constexpr bool CpuPicturesEligible(int profile, bool enhancementLayer, bool ownMetadata)
{
  // (Hades: and 20, of which the base view plays where it is not two views: single-layer, its own
  // RPU on every access unit as profile 5 has it)
  return ownMetadata && !enhancementLayer &&
         (profile == 5 || profile == 8 || profile == 10 || profile == 20);
}

// Hades: the size of a frame of the transport of native Dolby Vision, and of its mode: the window,
// the buffers that go out, the picture that a capture reads and the viewport of what is drawn
// over it are this size (one place for what was written in seven)
constexpr int TRANSPORT_WIDTH = 3840;
constexpr int TRANSPORT_HEIGHT = 2160;
// Hades (since 3.0): ... and of the smaller one, where it is asked for (Rasters)
constexpr int TRANSPORT_WIDTH_1080 = 1920;
constexpr int TRANSPORT_HEIGHT_1080 = 1080;

/*!
 * \brief Hades (since 3.0): the sizes that native output may go out in
 *
 * ETSI GS CCM 001 counts the bits of the tunnel over the picture that is sent, whatever its size
 * (6.4.1), and the kernel backends accept its 1920x1080 modes too (VICs 16 and 31 to 34). Nobody
 * has said that a display takes it there, so 1920x1080 is used only where the user turned it on
 * and saw it on the display in use (videoscreen.hadesdv1080, CWinSystemGbm::DVRasters()).
 */
enum class Rasters
{
  ONLY_2160 = 0, //!< 3840x2160, as always
  BOTH = 1, //!< ... and 1920x1080, where no mode of 3840x2160 is there for the video
  ONLY_1080 = 2, //!< its trial: only a mode of 1920x1080 counts
};

//! ... in words, for the log
constexpr const char* RasterText(Rasters rasters)
{
  return rasters == Rasters::ONLY_2160 ? "3840x2160"
         : rasters == Rasters::BOTH    ? "3840x2160 or 1920x1080"
                                       : "1920x1080";
}

//! The size is the smaller one
constexpr bool IsRaster1080(int width, int height)
{
  return width == TRANSPORT_WIDTH_1080 && height == TRANSPORT_HEIGHT_1080;
}

//! The sizes that native output may go out in now (the window system's answer, as DisplayTakesRate())
Rasters RastersNow();

//! ... and the one of the window, which the picture is placed on: 3840x2160, but in a window of
//! 1920x1080 where native output may go out in that size
struct RasterSize
{
  int width = TRANSPORT_WIDTH;
  int height = TRANSPORT_HEIGHT;
};
constexpr RasterSize RasterOfWindow(int width, int height, Rasters rasters)
{
  if (rasters == Rasters::ONLY_1080 ||
      (rasters == Rasters::BOTH && IsRaster1080(width, height)))
    return {TRANSPORT_WIDTH_1080, TRANSPORT_HEIGHT_1080};
  return {};
}
RasterSize RasterNow();

// Native Dolby Vision Standard output is sent as 3840x2160 progressive at a CTA rate from 23.976
// to 60 Hz (VICs 93 to 97 and their 1000/1001 variants): Dolby Vision Standard over HDMI goes up
// to 60 Hz, and the kernel backends accept only these timings. Hades: and as 1920x1080 at the same
// rates, where rasters has it.
inline bool IsTransportMode(int width,
                            int height,
                            double refresh,
                            bool interlaced,
                            Rasters rasters = Rasters::ONLY_2160)
{
  const bool sized = IsRaster1080(width, height)
                         ? rasters != Rasters::ONLY_2160
                         : width == TRANSPORT_WIDTH && height == TRANSPORT_HEIGHT &&
                               rasters != Rasters::ONLY_1080;
  if (!sized || interlaced)
    return false;
  for (const double rate :
       {24000.0 / 1001, 24.0, 25.0, 30000.0 / 1001, 30.0, 50.0, 60000.0 / 1001, 60.0})
    if (refresh > rate - 0.012 && refresh < rate + 0.012)
      return true;
  return false;
}

/*!
 * \brief Hades: the refresh rate of the output mode is what keeps a video from native output: it
 *        is not adjusted to the video (the user keeps the one set) and is none of the transport
 *        (100, 119.88, 120 or 144 Hz, or 48 Hz). Dolby Vision never takes another refresh rate
 *        than the one the video gets; the player information says why, and what to change.
 * \param interlacedOr3D the mode is interlaced or a 3D output (no transport mode at any rate)
 */
inline bool RefreshRateKeepsOrdinary(bool refreshFixed, double modeRate, bool interlacedOr3D)
{
  return refreshFixed && !interlacedOr3D &&
         !IsTransportMode(TRANSPORT_WIDTH, TRANSPORT_HEIGHT, modeRate, false);
}

//! Hades: a mode of an output, as the rule of native output looks at it
struct ModeTraits
{
  int width = 0;
  int height = 0;
  double refresh = 0;
  bool interlacedOr3D = false; //!< interlaced, double scan, or a mode with a 3D layout
};

//! Hades: what the modes of an output offer native output, at a refresh rate
enum class TransportModes
{
  //! no mode carries it: an HDMI 1.4 port, cable, adapter or TV input at a lower clock than
  //! 3840x2160 needs, or a DisplayPort dual-mode adapter of the first type
  NONE,
  //! some do, none at this refresh rate: an HDMI port of 300 MHz, as on Intel graphics of display
  //! version 9, has 3840x2160 at 24 to 30 Hz only
  OTHER_RATES,
  //! one at this refresh rate does
  AT_RATE,
};

/*!
 * \brief Hades: what a list of modes offers native output at a refresh rate
 *
 * The list is the driver's: a mode that the source or the link cannot carry is not in it (on i915
 * and amdgpu the driver checks the TMDS clock of each mode before listing it). A mode that fits only
 * as YCbCr 4:2:0 is listed, where the display declares 4:2:0 for it (i915 and amdgpu try that format
 * when RGB is over the clock): on an HDMI port of 340 MHz, 3840x2160 at 50 and 60 Hz. Such a mode
 * counts here; the kernel refuses the tunnel on it (DVBRIDGE_REFUSED "ycbcr420"), and native output
 * falls back to the ordinary output with that refusal in the log and the reason "link"
 * (DVBRIDGE::REFUSED::Code()). The rate is matched as Kodi matches the refresh rate of a resolution
 * (CResolutionUtils::FindDVTransportResolution(): 0.01 Hz).
 */
inline TransportModes TransportModesOf(const std::vector<ModeTraits>& modes,
                                       double refresh,
                                       Rasters rasters = Rasters::ONLY_2160)
{
  bool any = false;
  for (const auto& mode : modes)
  {
    if (!IsTransportMode(mode.width, mode.height, mode.refresh, mode.interlacedOr3D, rasters))
      continue;
    if (std::abs(mode.refresh - refresh) < 0.01)
      return TransportModes::AT_RATE;
    any = true;
  }
  return any ? TransportModes::OTHER_RATES : TransportModes::NONE;
}

/*!
 * \brief Hades: the refresh rates at which a list of modes offers native output, lowest first and
 *        each once (matched as TransportModesOf() matches a rate: 0.01 Hz)
 */
inline std::vector<double> TransportRatesOf(const std::vector<ModeTraits>& modes,
                                            Rasters rasters = Rasters::ONLY_2160)
{
  std::vector<double> rates;
  for (const auto& mode : modes)
  {
    if (!IsTransportMode(mode.width, mode.height, mode.refresh, mode.interlacedOr3D, rasters))
      continue;
    if (std::none_of(rates.begin(), rates.end(),
                     [&mode](double rate) { return std::abs(rate - mode.refresh) < 0.01; }))
      rates.push_back(mode.refresh);
  }
  std::sort(rates.begin(), rates.end());
  return rates;
}

//! Hades: a refresh rate as the log says it, to the thousandth of a hertz and without trailing
//! zeros (23.976, 29.97, 59.94, 60, 119.88)
inline std::string RateText(double rate)
{
  char text[32];
  std::snprintf(text, sizeof(text), "%.3f", rate);
  std::string s = text;
  while (!s.empty() && s.back() == '0')
    s.pop_back();
  if (!s.empty() && s.back() == '.')
    s.pop_back();
  return s;
}

/*!
 * \brief Hades: why the mode in use keeps native output away where the output has transport modes
 *        at other rates only ("noratemode" of ModeReason()), in the words of the log
 * \param rate the refresh rate of the mode in use
 * \param offered the rates at which the output offers native output (TransportRatesOf())
 *
 * Told from the modes that the driver lists, whatever the driver: a mode at a rate that the
 * transport never goes to (above 60 Hz, or 48 Hz) as that, with the rates that the output has; a
 * transport rate at which the output has no 3840x2160 mode with the rates it has instead, and where
 * those stop at 30 Hz, that an HDMI link of 300 MHz goes no further. (The line gave one example for
 * every output, Intel graphics of display version 9, also on NVIDIA and AMD, and also for a mode at
 * 120 Hz, where it is the rate of the mode and not the port that keeps native output away.)
 */
inline std::string NoRateModeReason(double rate,
                                    const std::vector<double>& offered,
                                    Rasters rasters = Rasters::ONLY_2160)
{
  const std::string size = RasterText(rasters);
  if (offered.empty())
    return "the output offers no " + size + " mode at the " + RateText(rate) +
           " Hz in use; Dolby Vision does not take another refresh rate than the video gets";
  std::string list;
  for (size_t i = 0; i < offered.size(); ++i)
    list += (i == 0 ? "" : i + 1 == offered.size() ? " and " : ", ") + RateText(offered[i]);
  if (!IsTransportMode(TRANSPORT_WIDTH, TRANSPORT_HEIGHT, rate, false))
    return "the output mode in use is at " + RateText(rate) +
           " Hz, and Dolby Vision goes out at " + size +
           " at 23.976 to 60 Hz only (this output "
           "offers it at " +
           list + " Hz); Dolby Vision does not take another refresh rate than the video gets";
  const bool upTo30 = rasters == Rasters::ONLY_2160 && offered.back() < 30.5 && rate > 30.5;
  return "this output offers " + size + " at " + list + " Hz only, not at the " + RateText(rate) +
         " Hz in use" +
         (upTo30 ? " (an HDMI link of 300 MHz, from an HDMI 1.4 port, cable, adapter or TV input, "
                   "reaches 30 Hz at 3840x2160)"
                 : "") +
         "; Dolby Vision does not take another refresh rate than the video gets";
}

/*!
 * \brief Hades: what of the state of native Dolby Vision output keeps it from being had, before
 *        anything of the display, the output or its mode (the first reasons of
 *        CWinSystemGbm::SupportsNativeDVOutput())
 * \param turnedOff turned off in the settings by the user (videoscreen.hadesdvnative)
 * \param disabled turned off after a failure, until a later video tries it again
 *        (CWinSystemGbm::DisableNativeDVOutput())
 * \param edidUnread the display's EDID could not be read when the video started
 * \param report the question is the one of what is told of the display: the HDR types that the
 *        system information lists and add-ons read (System.SupportedHDRTypes,
 *        CWinSystemGbm::GetDisplayHDRCapabilities(), through NativeDVOutputReachable())
 *
 * A failure does not count for the report: it is no property of the display or of the settings.
 * The next video tries native output again (after failures in a row, a later one), and the log and
 * the Dolby Vision page of the player information say that it was turned off, and why. Counted
 * there, it took Dolby Vision out of the list after a video that fell back to HDR10, as if the
 * display had lost it, and an add-on that chooses its streams by the list would have taken an HDR10
 * one for the very video that tries Dolby Vision again.
 */
enum class NativeState
{
  NONE, //!< none of these
  SETTINGS, //!< turned off in the settings ("settings")
  FAILED, //!< turned off after a failure (the code of the failure)
  EDID, //!< the EDID was not read ("edid")
};
constexpr NativeState NativeStateOf(bool turnedOff, bool disabled, bool edidUnread, bool report)
{
  return turnedOff             ? NativeState::SETTINGS
         : disabled && !report ? NativeState::FAILED
         : edidUnread          ? NativeState::EDID
                               : NativeState::NONE;
}

/*!
 * \brief Hades: why the output mode keeps a video from native output, as a reason code of the
 *        player information ("" where it does not)
 * \param anyMode the question is whether native output can be had in a transport mode at all,
 *        before Kodi chooses the mode for the video (WantsNativeOutputMode(), the HDR capabilities
 *        told to add-ons): only an output that offers no transport mode stands in the way then
 * \param refreshFixed the refresh rate is not adjusted to the video
 * \param haveMode, modeRate, modeIsTransport, modeInterlacedOr3D the mode that is set
 * \param offered a callable returning what the modes of the output offer at that rate
 *        (TransportModesOf()), consulted only if the mode set does not carry native output
 *
 * Codes: nomode (no mode of the output carries native output), refresh (the refresh rate is fixed
 * at one that native output does not go to), noratemode (the mode is not a transport mode, and the
 * output has none at its refresh rate: Dolby Vision never takes another refresh rate than the one
 * the video gets), mode (the mode is not a transport mode).
 */
template<class Offered>
inline const char* ModeReason(bool anyMode,
                              bool refreshFixed,
                              bool haveMode,
                              double modeRate,
                              bool modeIsTransport,
                              bool modeInterlacedOr3D,
                              Offered offered)
{
  const bool transportNow = haveMode && modeIsTransport;
  const TransportModes modes = transportNow ? TransportModes::AT_RATE : offered();
  if (!transportNow && modes == TransportModes::NONE)
    return "nomode";
  if (anyMode)
    return "";
  if (haveMode && RefreshRateKeepsOrdinary(refreshFixed, modeRate, modeInterlacedOr3D))
    return "refresh";
  if (!transportNow)
    return haveMode && modes == TransportModes::OTHER_RATES ? "noratemode" : "mode";
  return "";
}

inline const char* ModeReason(bool anyMode,
                              bool refreshFixed,
                              bool haveMode,
                              double modeRate,
                              bool modeIsTransport,
                              bool modeInterlacedOr3D,
                              TransportModes offered)
{
  return ModeReason(anyMode, refreshFixed, haveMode, modeRate, modeIsTransport,
                    modeInterlacedOr3D, [offered] { return offered; });
}

/*!
 * \brief Hades: whether the refresh rate, kept where it is set (it is not adjusted to the video),
 *        keeps every video from native output: it is none of the transport's ("refresh" in
 *        ModeReason()), or the output has no transport mode at it ("noratemode": an HDMI port of 300
 *        MHz has 3840x2160 at 24 to 30 Hz only). Dolby Vision never takes another refresh rate than
 *        the one the video gets, so there no video goes out natively, in whatever mode it opens.
 *        Asked before a video, where the output has a transport mode at all (ModeReason() with
 *        anyMode): the Dolby Vision that add-ons are told of (NativeDVOutputReachable()). A mode
 *        that carries native output, and an interlaced or 3D one (left out as in
 *        RefreshRateKeepsOrdinary()), keep nothing.
 * \param offered a callable returning what the modes of the output offer at that rate
 *        (TransportModesOf()), only if the other conditions do not decide
 */
template<class Offered>
inline bool RefreshRateKeepsFromTransport(bool refreshFixed,
                                          double modeRate,
                                          bool modeIsTransport,
                                          bool modeInterlacedOr3D,
                                          Offered offered)
{
  if (!refreshFixed || modeIsTransport || modeInterlacedOr3D)
    return false;
  return RefreshRateKeepsOrdinary(refreshFixed, modeRate, modeInterlacedOr3D) ||
         offered() != TransportModes::AT_RATE;
}

inline bool RefreshRateKeepsFromTransport(bool refreshFixed,
                                          double modeRate,
                                          bool modeIsTransport,
                                          bool modeInterlacedOr3D,
                                          TransportModes offered)
{
  return RefreshRateKeepsFromTransport(refreshFixed, modeRate, modeIsTransport, modeInterlacedOr3D,
                                      [offered] { return offered; });
}

// Above 30 Hz, the transport needs a display that takes Dolby Vision at 2160p60 (VICs 96 and 97):
// every version 2 Dolby VSVDB, and the version 1 blocks that advertise it.
inline bool TransportRateNeeds2160p60(double refresh)
{
  return refresh > 30.5;
}

//! The display takes native output at this refresh rate (see TransportRateNeeds2160p60), at
//! 3840x2160: at 1920x1080 it takes every one of the transport.
bool DisplayTakesRate(double refresh);

//! Native output now, in the current output mode (the renderer's question).
bool WantsNativeOutput(const VideoPicture* picture);
//! Native output in a transport mode, whatever the current mode: the stream and the decoder set
//! up for it (dual-layer decoding, mode selection) before the output switches to that mode.
bool WantsNativeOutputMode(const CDVDStreamInfo& stream);
bool WantsNativeOutputMode(const VideoPicture* picture);
//! Hades: what the output of a video that opens will be (CModeChangeHold::Video)
enum class OpenedOutput
{
  ORDINARY = 1, //!< without HDR signalling
  HDR = 2, //!< with HDR signalling (HDR10, HLG, Dolby Vision that is not sent natively)
  NATIVE_DV = 3, //!< native Dolby Vision, where a transport mode can carry it
};
//! ... told by VideoPlayer from before the change of mode that it makes for that video to after
//! it, with the resolution it sets (the window system may hold that change for the commit that
//! sets up the output of the video, so that the display changes once: CModeChangeHold)
//! (Hades: deep, the stream has more than 8 bits per component: the depth of the link that the
//! mode carries for it, LinkDepth.h)
//! (Hades: stereoAsSdr, a 3D video whose HDR goes out as SDR by the choice for 3D video,
//! Stereo3DAsSdrOf(): told as HDR all the same, whose output the change of mode can be held for,
//! as it sets up its colours and the depth of the link after its mode; where it is not held, the
//! link carries SDR with the mode, not HDR first, LinkContentOfMode())
void ModeChangeForVideo(OpenedOutput output,
                        int resolution,
                        bool deep = false,
                        bool stereoAsSdr = false);
void ModeChangeForVideoDone();
//! ... and what it is, by what the stream says before its decoder is open
constexpr OpenedOutput OutputOfStream(bool nativeDV, bool hdrType, bool pqOrHlg)
{
  return nativeDV ? OpenedOutput::NATIVE_DV
         : hdrType || pqOrHlg ? OpenedOutput::HDR
                              : OpenedOutput::ORDINARY;
}

//! A new video starts (VideoPlayer, once per file, before its input and streams open): the display
//! is looked at again and, when it changed, native output disabled by a failure is tried with it.
void NewVideo();
//! Hades: the count of NewVideo() (any thread): the number of the video of now. A picture takes it with
//! its stream (VideoPicture::doviVideo)
unsigned int VideoNumber();

// One direction offered for an SDR video. This never enters the saved
// output choices of a file or the settings of the display.
enum class SdrAction : uint8_t
{
  NONE,
  TO_DV,
  TO_SDR
};
SdrAction SdrPanelAction(unsigned int video);
bool RequestSdrAction(unsigned int video, SdrAction action);
//! Hades: a picture profile was chosen by hand for the video of now (settings/HadesProfilesKodi.h): what
//! native Dolby Vision output read of it when it started (the trims sent, the black lifted, the
//! content mapping v4.0) is read again with its next frame, and so are the mappings that Hades made with the
//! video (any thread)
void PictureProfileChanged();

//! Hades: why the light and the colour of the film cannot be changed in the picture that plays (a string of
//! strings.po: the display makes it, it is drawn without shaders...); nothing where they can
std::optional<uint32_t> PictureByHandRefused();
//! Hades: how the picture of the video of now goes out, for which settings of a picture profile reach it (the
//! application thread)
KODI::SETTINGS::PROFILES::COMPARE::Route PictureProfileRoute();
//! The video opened (its input and demuxer): after a failure, it counts towards trying native
//! output again.
void VideoOpened();
//! Hades: what in a Dolby Vision video stream itself keeps the bridge from it, whatever the
//! display and the settings say (StreamKeptOutOf())
enum class StreamKeptOut
{
  NONE,
  INTERLACED, //!< interlaced: neither native output nor the reconstruction takes it
  STEREO, //!< 3D, two views: neither native output nor the reconstruction takes it
  RASTER, //!< larger than native output takes in (SourceFitsRaster())
};

/*!
 * \brief Hades: what in a Dolby Vision video stream, as it opens, keeps it from the bridge
 *        whatever the display and the settings say: the conditions of Eligible() and
 *        ConversionEligible() that are the stream's own
 * \param dolbyVision the stream is Dolby Vision (its configuration record has a profile)
 * \param softwareProbe a probe decoded in software (thumbnails, details): nothing is said of it
 *
 * Said once a video (DolbyVisionWithoutNativeOutput()): an interlaced or 3D Dolby Vision video
 * played from its base layer without a word in the log, and the line for a picture larger than
 * native output takes in was in a function that nothing called.
 */
constexpr StreamKeptOut StreamKeptOutOf(
    bool dolbyVision, bool softwareProbe, bool interlaced, bool stereo, bool fitsRaster)
{
  if (!dolbyVision || softwareProbe)
    return StreamKeptOut::NONE;
  return interlaced    ? StreamKeptOut::INTERLACED
         : stereo      ? StreamKeptOut::STEREO
         : !fitsRaster ? StreamKeptOut::RASTER
                       : StreamKeptOut::NONE;
}

//! Hades: the line of the log for what StreamKeptOutOf() found ("" for NONE)
inline std::string StreamKeptOutReason(StreamKeptOut why,
                                       int width,
                                       int height,
                                       const std::string& stereoMode)
{
  switch (why)
  {
    case StreamKeptOut::INTERLACED:
      return "Dolby Vision is not used for this video, natively or reconstructed: it is "
             "interlaced, and the bridge takes progressive pictures only. It plays as Kodi plays "
             "it, from its base layer";
    case StreamKeptOut::STEREO:
      // (Hades: native output carries one picture, never two views; the reconstruction takes each
      // view as a picture of its own where it is had, CWinSystemBase::RebuildsDolbyVisionIn3D(),
      // and the line "3D video (...): goes out as ..." says what went out)
      return "native Dolby Vision output is not used for this video: it is 3D (" + stereoMode +
             "), and native output carries one picture of one view. Where Dolby Vision is rebuilt "
             "in 3D, each view is rebuilt and goes out as HDR10 or SDR (the line \"3D video\" "
             "says which); elsewhere it plays as Kodi plays it, from its base layer";
    case StreamKeptOut::RASTER:
      return "native Dolby Vision output is not used for this video: its picture is " +
             std::to_string(width) + "x" + std::to_string(height) +
             ", and native output takes pictures up to " + std::to_string(SOURCE_MAX_WIDTH) + "x" +
             std::to_string(SOURCE_MAX_HEIGHT) +
             " (scaled to the 3840x2160 of the transport). It plays as Kodi plays it";
    default:
      return "";
  }
}

//! A Dolby Vision video opened without native output (VideoPlayer, once per file): what in the
//! stream itself keeps the bridge from it is said in the log (StreamKeptOutOf()); else, when the
//! display offers Dolby Vision Low-Latency only (a TV input in its game mode, or a display that has
//! no other form), the user is told why, once for that state of the display.
void DolbyVisionWithoutNativeOutput(const CDVDStreamInfo& stream);

//! Hades: the Dolby Vision video stream that opened last may go out as HLG where it is not sent
//! natively: the stream is coded with the HLG transfer or says it is HLG, or its base layer is HLG
//! (BaseLayerTransferOf(): profiles 8.4 and 10.4). For "Video at its own rate with VRR", which takes
//! no HLG (VRR_VIDEO::Decide()).
bool StreamOutputMayBeHlg();

//! Hades: what the settings say of a Dolby Vision stream that is not sent natively
enum class ConversionSetting
{
  NEEDED, //!< reconstructed and sent as HDR10 when its base layer is no picture by itself
  ALSO_ENHANCEMENT, //!< ... and also when it has an enhancement layer
  //! nothing: the user chose Kodi's own output for the video, or native output measured
  //! (ConversionSettingFor())
  NEVER,
  //! Hades: only a stream whose base layer is no picture by itself, which has no other picture to
  //! show (videoscreen.hadesdvashdr10 off: the setting is for the streams whose base layer is a
  //! picture); not profile 8.1 (nor 10.1, AV1) for Dolby Vision sent as HDR10+ either
  NO_PICTURE_ONLY,
  //! every one, whatever its profile: the picture is mapped to the display (projectors), which
  //! only a reconstructed picture can be; or the user chose it for the video that plays
  EVERY,
};

/*!
 * \brief Hades: the output that the user chose for the Dolby Vision video that plays, in the video
 *        settings of the player; for that video only (VideoPlayer forgets it when the next file
 *        starts, DVBRIDGE::NewVideo())
 *
 * AUTOMATIC: as the settings say (native output where the display takes it). HDR10: never native;
 * reconstructed and sent as HDR10, whatever the stream's profile, mapped to the display where
 * that is set (Hades: and as HDR10+ where "Send it as HDR10+ where the display takes it" says so:
 * the choice of that name kept for a file before 1.0 RC7; from then the list offers REBUILT_HDR10
 * and REBUILT_HDR10PLUS, which decide that for the video: RebuiltHdr10PlusOf()). KODI: never
 * native, never reconstructed: as Kodi plays it. MEASURED (Hades): native, with metadata that Hades
 * measures from the HDR10 base layer as it plays, in place of the stream's own (its RPU and its
 * enhancement layer are left aside), as HDR10 is sent with "HDR10 as Dolby Vision, measured"; only
 * where the base layer is the HDR10 version of the film (MeasuredInPlaceOfOwn()). Some Blu-ray
 * discs carry a Dolby Vision grade with flat metadata, which a user may like less than the measured
 * one (issue #6, 2026-10-26).
 *
 * Hades: the choice is also offered for an HDR10 or HDR10+ video, where the display takes native
 * Dolby Vision (ChoiceOffered()): AUTOMATIC, as the settings say; MEASURED, native Dolby Vision
 * measured from the HDR10 picture, as "HDR10 as Dolby Vision, measured" does
 * (videoscreen.hadesdvfromhdr10), whatever that setting says; DOLBY_VISION, for HDR10+, native Dolby
 * Vision made from its HDR10+ metadata, as videoscreen.hadesdvfromhdr10plusmode does, whatever that
 * setting says and also where the display takes HDR10+; KODI, as Kodi plays it, without Dolby Vision. The demuxer makes such a
 * stream Dolby Vision or gives it back (CDVDDemux::DVOutputChoiceChanged()).
 */
enum class OutputChoice
{
  AUTOMATIC = 0,
  HDR10 = 1,
  KODI = 2,
  MEASURED = 3,
  DOLBY_VISION = 4,
  //! Hades: for a video with both Dolby Vision and HDR10+ metadata of its own, its HDR10+ (DualVerdictOf());
  //! for any other, as AUTOMATIC. (DOLBY_VISION, for such a video: its own Dolby Vision.)
  HDR10PLUS = 5,
  //! Hades: never native; reconstructed and sent as plain HDR10, whatever "Send it as HDR10+ where
  //! the display takes it" (videoscreen.hadesdvashdr10plus) says: "Dolby Vision as HDR10" in the
  //! list from 1.0 RC7, so that it can be compared with REBUILT_HDR10PLUS. (HDR10 is that choice as
  //! it was kept for a file before: HDR10 or HDR10+ as that setting says, as it was then.)
  REBUILT_HDR10 = 6,
  //! Hades: never native; reconstructed and sent as HDR10+, with dynamic metadata measured from the
  //! rebuilt picture, whatever that setting says: "Dolby Vision as HDR10+"; offered only where the
  //! display takes HDR10+ and the picture is not mapped to it (RebuiltHdr10PlusOffered())
  REBUILT_HDR10PLUS = 7,
  //! Hades: "As SDR", for any HDR video (Dolby Vision, HDR10, HDR10+, HLG), on an output that would
  //! send its HDR: never native, no HDR signalling, the picture mapped to SDR as on a display without
  //! HDR (by the tone mapping method of the video: the bridge's mapping with the method of a
  //! reference display, Kodi's with its own). Dolby Vision is reconstructed and mapped where that
  //! is done on a display without HDR (SdrConversionEligible()); elsewhere its base layer is mapped.
  //! For a display whose HDR looks worse than its SDR (a projector, a TV with a poor HDR mode).
  //! Where the output takes no HDR, every video goes out as SDR already, and it is not offered.
  //! The idea of SDR in the list of a video's output is YBLOD's (its kodi-9962), and CroqueMr's.
  SDR = 8,
};

//! Native output may be had with this choice (Hades: HDR10PLUS leaves it aside only for a video
//! with HDR10+ of its own, by the stream: CDVDStreamInfo::doviHdr10PlusWins)
constexpr bool NativeAllowed(OutputChoice choice)
{
  return choice == OutputChoice::AUTOMATIC || choice == OutputChoice::MEASURED ||
         choice == OutputChoice::DOLBY_VISION || choice == OutputChoice::HDR10PLUS;
}

/*!
 * \brief Hades: whether a Dolby Vision stream of this profile may go out natively
 *
 * Profile 20, Dolby Vision in MV-HEVC (the 3D films made for the Vision Pro, Apple's only Dolby
 * Vision for stereo video), only where the person asked for it and saw it on this display
 * (tried20: SendsProfile20()): nobody was seen doing it yet. Its base view with its RPU goes out as
 * the profile of one view that its base layer is that of, on the same conditions, and the cable is
 * the same: it says no profile, and the bridge is told none. With compatibility 0 (IPT-PQ-c2, as
 * Dolby defines it) that is profile 5; with 4 (HLG) it is 8.4, sent only where its RPU declares its
 * HDR picture in ST 2084 (BaseLayerComposable()), else played as HLG. Not tried, or where native
 * output is not to be had, the first is rebuilt by the bridge and sent as HDR10, or mapped to SDR
 * (BaseLayerIsNoPicture()), and the second plays as HLG. (Its two views, a 3D picture, never go out
 * in Dolby Vision: no display takes Dolby Vision in 3D over HDMI, and a stereoscopic video is never
 * eligible: Eligible().)
 */
constexpr bool NativeProfile(int profile, bool tried20)
{
  return profile != 20 || tried20;
}

//! ... and whether a stream of profile 20 may, on the output of now (videoscreen.hadesdvprofile20, and
//! the Yes of its trial)
bool SendsProfile20();

//! Hades: a choice that reconstructs every Dolby Vision stream for output as HDR10, and never sends
//! it natively: HDR10 (as kept for a file before 1.0 RC7), REBUILT_HDR10 and REBUILT_HDR10PLUS,
//! which differ only in what goes out with the rebuilt picture (RebuiltHdr10PlusOf())
constexpr bool RebuiltChoice(OutputChoice choice)
{
  return choice == OutputChoice::HDR10 || choice == OutputChoice::REBUILT_HDR10 ||
         choice == OutputChoice::REBUILT_HDR10PLUS;
}

//! What decides whether a stream is reconstructed and sent as HDR10, with this choice (MEASURED:
//! never; where native output is not to be had, its HDR10 base layer plays as Kodi plays it;
//! DOLBY_VISION, a choice for an HDR10+ stream: as the settings say, as AUTOMATIC; Hades: every one
//! with HDR10, REBUILT_HDR10 and REBUILT_HDR10PLUS, RebuiltChoice(); never with SDR, which sends no
//! HDR)
constexpr ConversionSetting ConversionSettingFor(ConversionSetting settings, OutputChoice choice)
{
  return RebuiltChoice(choice) ? ConversionSetting::EVERY
         : choice == OutputChoice::KODI || choice == OutputChoice::MEASURED ||
                 choice == OutputChoice::SDR
             ? ConversionSetting::NEVER
             : settings;
}

//! Hades: what the video that plays is, for the choice of its output (ChoiceSourceOf())
enum class ChoiceSource
{
  NONE, //!< SDR, or not known: there is nothing to choose
  DOLBY_VISION, //!< the stream's own Dolby Vision
  HDR10, //!< HDR10 without HDR10+ (also once it is measured as Dolby Vision)
  HDR10PLUS, //!< HDR10+ (also once its HDR10+ metadata are sent as Dolby Vision)
  HLG, //!< HLG (also once it is converted to PQ and sent as Dolby Vision)
};

/*!
 * \brief Hades: what the video that plays is, for the choice of its output
 * \param profile the Dolby Vision profile of its video stream (0: none)
 * \param origin what its Dolby Vision is made from where it is not its own: 1 its HDR10+ metadata,
 *        2 the picture, measured (CDVDStreamInfo::doviFromHdr10Plus, doviMeasured); Hades: 3 an HLG
 *        picture, converted to PQ and measured (CDVDStreamInfo::doviFromHlg): an HLG video
 * \param pq the stream is coded with the PQ transfer, or its HDR type is HDR10 or HDR10+, as the
 *        demuxer says it when the stream opens
 * \param hdr10Plus HDR10+ metadata were found in its packets (CDVDDemuxFFmpeg::ProbeHdr10Plus())
 * \param hlg Hades: the stream is coded with the HLG transfer, or its HDR type is HLG (up to 1.0 an
 *        HLG video had no choice: HLG sent as Dolby Vision was the setting's alone)
 */
constexpr ChoiceSource ChoiceSourceOf(
    int profile, int origin, bool pq, bool hdr10Plus, bool hlg = false)
{
  return origin == 3   ? ChoiceSource::HLG
         : origin == 1 ? ChoiceSource::HDR10PLUS
         : origin == 2 ? (hdr10Plus ? ChoiceSource::HDR10PLUS : ChoiceSource::HDR10)
         : profile > 0 ? ChoiceSource::DOLBY_VISION
         : hdr10Plus   ? ChoiceSource::HDR10PLUS
         : pq          ? ChoiceSource::HDR10
         : hlg         ? ChoiceSource::HLG
                       : ChoiceSource::NONE;
}

/*!
 * \brief Hades: whether an HDR10 stream is measured as native Dolby Vision
 *        (DVBRIDGE::Hdr10AsDolbyVision()), by the setting and the choice for the video
 * \param setting videoscreen.hadesdvfromhdr10
 * \param native the display takes native Dolby Vision in a mode that carries it
 */
constexpr bool Hdr10AsDolbyVisionFor(bool setting, OutputChoice choice, bool native)
{
  return native && (choice == OutputChoice::MEASURED || (choice == OutputChoice::AUTOMATIC && setting));
}

//! Hades: the values of videoscreen.hadeshlgasdv (HLG as Dolby Vision)
enum class HlgMode
{
  //! only where this output cannot send HLG and the display takes Dolby Vision (the default)
  AUTO = 0,
  ON = 1, //!< wherever the display takes native Dolby Vision
  OFF = 2, //!< never: HLG plays as HLG
};

/*!
 * \brief Hades: whether an HLG stream is sent as native Dolby Vision (DVBRIDGE::HlgAsDolbyVision(),
 *        videoscreen.hadeshlgasdv), by the setting, the choice for the video and what the output
 *        sends
 * \param mode videoscreen.hadeshlgasdv
 * \param native the display takes native Dolby Vision in a mode that carries it
 * \param hlgSendable the output can send HLG as HLG: it has HDR metadata (HDR_OUTPUT_METADATA) and
 * the
 *        display declares the HLG transfer
 * \param whenNeededAllowed <video><dvfromhdr10whenneeded> of advancedsettings.xml (true by default:
 * the
 *        switch that HDR10 measured as Dolby Vision, when needed, has, for a comparison)
 *
 * ON: wherever native output is had. AUTO: only where HLG cannot be sent and native output is had,
 * which is the one way for the video to keep its HDR (Kodi maps it to SDR otherwise, as it does an
 * HDR10 video: Hdr10AsDolbyVision()). OFF: never. All three only where the user has chosen nothing
 * else for the video (AUTOMATIC). Hades: the user may choose for an HLG video (ChoiceSourceOf():
 * HLG): DOLBY_VISION, "HLG as Dolby Vision", wherever native output is had, whatever the setting
 * says (as ON); any other choice (Kodi's own output, SDR) keeps it from Dolby Vision.
 */
constexpr bool HlgAsDolbyVisionFor(
    HlgMode mode, OutputChoice choice, bool native, bool hlgSendable, bool whenNeededAllowed = true)
{
  if (choice == OutputChoice::DOLBY_VISION)
    return native;
  return native && choice == OutputChoice::AUTOMATIC &&
         (mode == HlgMode::ON || (mode == HlgMode::AUTO && !hlgSendable && whenNeededAllowed));
}

/*!
 * \brief Hades: the transfer characteristic that a decoder gives the pictures of an HEVC stream:
 * the
 *        one of its VUI, or the preferred one of an alternative transfer characteristics SEI
 *        (payload 147) where there is one that names a transfer
 *
 * FFmpeg 9.0.2 (hevc/hevcdec.c export_stream_params_from_sei()) sets the decoder's transfer, and so
 * that of every picture, to the SEI's when it is one that av_color_transfer_name() names (0 to 18)
 * and is not 2 (unspecified). An HLG stream that only says HLG there (VUI 14, BT.2020 10-bit, and
 * the SEI 18, as DVB broadcasts do: "HLG10") is decoded as HLG, so it is HLG here too.
 */
constexpr int HlgTransferOf(int vuiTransfer, int alternativeTransfer)
{
  return alternativeTransfer >= 0 && alternativeTransfer <= 18 && alternativeTransfer != 2
             ? alternativeTransfer
             : vuiTransfer;
}

/*!
 * \brief Hades: whether the stream is one that can be sent as Dolby Vision from its HLG: coded as
 *        BT.2100 HLG says (the ARIB STD-B67 transfer, BT.2020 primaries and the BT.2020 matrix for
 *        non-constant luminance), in 10 bits or in 8 bits and 4:2:0, in limited range, a single
 *        layer that is not interlaced (the measurement and the conversion are written for a 10-bit
 *        picture of exactly that; an 8-bit one is given to them as the same picture in 10 bits,
 *        each code v as v << 2: dvbridge_gl_widen.h)
 * \param aribB67 the transfer characteristic of the stream is ARIB STD-B67 (18), as the decoder
 *        gives it (HlgTransferOf(): the VUI's, or the SEI's that says HLG for a VUI of BT.2020
 *        10-bit).
 *        Not PQ, nor BT.709, nor unspecified: fail-closed, they stay as they are
 * \param progressive the stream says nothing against it (not interlaced, not two views)
 */
constexpr bool HlgDolbyVisionEligible(bool aribB67,
                                      bool bt2020Primaries,
                                      bool bt2020Ncl,
                                      int bitDepth,
                                      bool chroma420,
                                      bool fullRange,
                                      bool progressive)
{
  return aribB67 && bt2020Primaries && bt2020Ncl && (bitDepth == 10 || bitDepth == 8) &&
         chroma420 && !fullRange && progressive;
}

/*!
 * \brief Hades: why an HLG stream (the ARIB STD-B67 transfer in BT.2020) is not one that
 *        HlgDolbyVisionEligible() takes, for kodi.log: nullptr when it is one, and when its pixel
 *        format is not known yet (bitDepth 0), so that nothing is said before it is
 * \param bitDepth the depth of its luma samples, 0 while the pixel format is not known
 * \param chromaW, chromaH log2 of the horizontal and vertical subsampling of its chroma
 */
constexpr const char* HlgDolbyVisionIneligibility(
    bool bt2020Ncl, int bitDepth, int chromaW, int chromaH, bool fullRange, bool progressive)
{
  if (bitDepth == 0)
    return nullptr;
  if (bitDepth != 10 && bitDepth != 8)
    return "its samples are neither of 8 nor of 10 bits";
  if (chromaW != 1 || chromaH != 1)
    return chromaW == 1 && chromaH == 0   ? "its chroma is 4:2:2"
           : chromaW == 0 && chromaH == 0 ? "its chroma is 4:4:4"
                                          : "its chroma is not 4:2:0";
  if (!bt2020Ncl)
    return "its matrix is not BT.2020 for non-constant luminance";
  if (fullRange)
    return "it is in full range";
  if (!progressive)
    return "it is interlaced";
  return nullptr;
}

/*!
 * \brief The setting of the conversion (videoscreen.hadesdvashdr10, videoscreen.hadesdvashdr10fel)
 *        and of the mapping to the display (videoscreen.hadesdvhdr10map), as one
 *
 * The mapping can only be done to a reconstructed picture: while it is on, every Dolby Vision
 * stream that is reconstructed at all is (EVERY). Hades: while the conversion is off, only a
 * stream whose base layer is no picture by itself is (NO_PICTURE_ONLY): played as it is, which is
 * how Kodi plays it, its colours are wrong (issue #2: profile 5 green and purple with the setting
 * off). The setting is for the streams whose base layer is a picture by itself.
 */
constexpr ConversionSetting ConversionSettingOf(bool convert, bool alsoEnhancement, bool mapped)
{
  return !convert ? ConversionSetting::NO_PICTURE_ONLY
         : mapped ? ConversionSetting::EVERY
         : alsoEnhancement ? ConversionSetting::ALSO_ENHANCEMENT
                           : ConversionSetting::NEEDED;
}

/*!
 * \brief Whether the base layer of a Dolby Vision stream is no picture by itself
 *
 * The base layer of profile 5 is not HDR10, HLG or SDR (it is in IPTPQc2): played as it is, which
 * is how Kodi plays it, its colours are wrong, and the reconstruction is the only picture there
 * is. The same goes for an AV1 stream of profile 10 whose record says that its base layer is
 * compatible with nothing (bl_signal_compatibility_id 0; by the profile, no such stream was at
 * hand). The base layer of every other stream is a picture by itself, the version made for
 * displays without Dolby Vision.
 *
 * Hades: and profile 20 (MV-HEVC) with compatibility 0, which Dolby's table of profiles defines as
 * profile 5: "None, Dolby Vision proprietary 10 bit", BT.2020 with "PQ with reshaping" and the
 * matrix IPT-PQ-C2 of SMPTE ST 2128 (Dolby Vision bitstream profiles, Online Delivery Kit). Before,
 * its base view was shown as it is, as PQ in BT.2020: green and purple, as users of other players
 * report of such files. (Its compatibility 4 is HLG, a picture by itself.)
 */
constexpr bool BaseLayerIsNoPicture(int profile, int compatibility)
{
  return profile == 5 || (profile == 10 && compatibility == 0) ||
         (profile == 20 && compatibility == 0);
}

/*!
 * \brief Hades: whether the base layer of a Dolby Vision stream is the HDR10 version of its film:
 *        profile 7 (whose base layer compatibility is 6, the HDR10 of a Blu-ray disc), 8.1, and 10.1
 *
 * A picture by itself, made for displays without Dolby Vision, in PQ and BT.2020. The
 * reconstruction (the RPU and, in profile 7 with a full enhancement layer, its residual) is the
 * picture as it was graded, with the metadata of each picture. Profile 10 is the Dolby Vision of
 * AV1, single-layer as 8 is, with the same base layer compatibilities (Dolby Vision bitstream
 * profiles: 10.1 HDR10, 10.2 SDR, 10.4 HLG, 10.0 none).
 */
constexpr bool BaseLayerIsHdr10(int profile, int compatibility)
{
  return (profile == 7 && compatibility == 6) ||
         ((profile == 8 || profile == 10) && compatibility == 1);
}

/*!
 * \brief Hades: whether a choice of output (OutputChoice) is offered for a stream of this profile
 *        and base layer compatibility
 *
 * Not KODI where the base layer is no picture by itself (BaseLayerIsNoPicture()): played as Kodi
 * plays it, its colours are wrong, which is why such a stream is reconstructed where it is not
 * sent natively. MEASURED only where the base layer is HDR10 (BaseLayerIsHdr10()): the measurement
 * is of an HDR10 picture. Every other choice for every stream.
 */
constexpr bool OutputChoiceOffered(OutputChoice choice, int profile, int compatibility)
{
  if (choice == OutputChoice::MEASURED)
    return BaseLayerIsHdr10(profile, compatibility);
  return choice != OutputChoice::KODI || !BaseLayerIsNoPicture(profile, compatibility);
}

/*!
 * \brief Hades: whether a choice of output is offered for a video of this kind
 *
 * Dolby Vision: as OutputChoiceOffered() says, and never DOLBY_VISION (it is Dolby Vision already).
 * HDR10: AUTOMATIC, MEASURED and KODI. HDR10+: AUTOMATIC, DOLBY_VISION and KODI (MEASURED would
 * leave its HDR10+ metadata aside, which the demuxer never does: its own metadata always win,
 * CDVHdr10Plus). Hades: HLG: AUTOMATIC, DOLBY_VISION ("HLG as Dolby Vision", HlgAsDolbyVisionFor())
 * and KODI (HLG as it is); and SDR for every one of them. Anything else: AUTOMATIC only. Whether the
 * display takes what is chosen is for the window system to say (DVBRIDGE::OutputChoiceAvailable()).
 */
//! Hades: dual, a Dolby Vision video with HDR10+ metadata of its own (DVBRIDGE::DualHdr10PlusFound()): for
//! one whose base layer is HDR10, DOLBY_VISION (its own) and HDR10PLUS (its HDR10+) too
constexpr bool ChoiceOffered(OutputChoice choice,
                             ChoiceSource source,
                             int profile,
                             int compatibility,
                             bool dual = false)
{
  if (choice == OutputChoice::AUTOMATIC)
    return true;
  if (choice == OutputChoice::SDR)
    return source != ChoiceSource::NONE;
  switch (source)
  {
    case ChoiceSource::DOLBY_VISION:
      if (choice == OutputChoice::DOLBY_VISION || choice == OutputChoice::HDR10PLUS)
        return dual && BaseLayerIsHdr10(profile, compatibility);
      return OutputChoiceOffered(choice, profile, compatibility);
    case ChoiceSource::HDR10:
      return choice == OutputChoice::MEASURED || choice == OutputChoice::KODI;
    case ChoiceSource::HDR10PLUS:
    case ChoiceSource::HLG:
      return choice == OutputChoice::DOLBY_VISION || choice == OutputChoice::KODI;
    default:
      return false;
  }
}

//! Hades: a choice kept for a file (the output memory, DVOutputMemory.h) is used again for it when
//! it opens; whether it is still offered is known when its video stream opens. For its own Dolby
//! Vision that is known then (ChoiceOffered()); an HDR10 stream is known to be HDR10+ only from its
//! packets, so a choice kept for an HDR10 or HDR10+ stream stays until the demuxer looks at them
//! (one that does not apply does nothing there: Hdr10AsDolbyVisionFor(), Hdr10PlusAsDolbyVision()).
//! Anything else (SDR, HLG, a Dolby Vision file where an HDR10 one was) gives it up.
//! Hades: a Dolby Vision video is known to have HDR10+ of its own only from its packets too: a choice of
//! its Dolby Vision or of its HDR10+ kept for it stays (where its HDR10+ is not found, either one plays
//! it as AUTOMATIC does).
//! Hades: SDR is kept for any HDR video, and an HLG video keeps what is offered for it.
constexpr bool KeptChoiceHolds(OutputChoice choice, ChoiceSource source, int profile, int compatibility)
{
  if (source == ChoiceSource::HDR10 || source == ChoiceSource::HDR10PLUS)
    return choice == OutputChoice::AUTOMATIC || choice == OutputChoice::MEASURED ||
           choice == OutputChoice::DOLBY_VISION || choice == OutputChoice::KODI ||
           choice == OutputChoice::SDR;
  return ChoiceOffered(choice, source, profile, compatibility, source == ChoiceSource::DOLBY_VISION);
}

//! Hades: videoscreen.hadesdualhdr, which of its own metadata a video with both Dolby Vision and HDR10+
//! metadata of its own is sent with, on a display that takes both
enum class DualHdr
{
  DOLBY_VISION = 0, //!< Dolby Vision, as before (the default)
  HDR10PLUS = 1, //!< HDR10+: its base layer (the HDR10 picture) with its own HDR10+ metadata
};

//! Hades: what a video with both is sent with, and why (DualVerdictOf())
enum class DualVerdict
{
  DOLBY_VISION, //!< Dolby Vision, as the setting says
  DOLBY_VISION_CHOSEN, //!< Dolby Vision, as the user chose for the video (OutputChoice::DOLBY_VISION)
  HDR10PLUS, //!< HDR10+, as the setting says
  HDR10PLUS_CHOSEN, //!< HDR10+, as the user chose for the video (OutputChoice::HDR10PLUS)
  DISPLAY, //!< as before: the display does not take both
  BASE_LAYER, //!< as before: its base layer is not HDR10, so there is no HDR10+ picture to send
  OTHER_CHOICE, //!< as the user chose for the video: another output, which stands
  //! HDR10+, on a display that takes HDR10+ and not native Dolby Vision: a video of profile 8.1 (or 10.1) that
  //! the settings would rebuild for output as HDR10 (with HDR10+ measured from the picture, "Send it as
  //! HDR10+ where the display takes it"), whose own HDR10+ metadata describe its base layer as graded
  HDR10PLUS_DISPLAY,
  //! as before, on such a display: a video of profile 8.1 (or 10.1) that is not rebuilt, whose base layer goes to
  //! the ordinary output with its own HDR10+ metadata already
  BASE_LAYER_HDR10PLUS,
  //! as before, on such a display: Dolby Vision rebuilt as HDR10 is mapped to the display
  //! (videoscreen.hadesdvhdr10map), and HDR10+ describes a picture as it was mastered
  MAPPED,
};

/*!
 * \brief Hades: what a Dolby Vision video whose packets carry HDR10+ metadata of its own is sent with
 * \param setting videoscreen.hadesdualhdr (DualHdr)
 * \param choice the output chosen for the video
 * \param profile, compatibility its Dolby Vision profile and base layer compatibility
 * \param nativeDV the display takes native Dolby Vision in a mode that carries it
 * \param hdr10Plus HDR10+ metadata can be sent to the display (its block, and the connector's
 *        HDR10PLUS_VSIF: CWinSystemGbm::HDR10PlusOutputVersion())
 * \param rebuilt where native output is not had, the settings rebuild a video of this profile for
 *        output as HDR10 (ConversionTargetOf(), with the output chosen as the settings say)
 * \param mapped the settings map Dolby Vision rebuilt as HDR10 to the display
 *        (videoscreen.hadesdvhdr10map)
 *
 * HDR10+ only where its base layer is HDR10 (BaseLayerIsHdr10(): profile 7 of a Blu-ray disc, 8.1, 10.1), whose
 * HDR10+ metadata describe that picture; only where the display takes both; with the output chosen for the
 * video as the settings say (AUTOMATIC) or as HDR10+. Everything else is sent as before.
 *
 * Hades: on a display that takes HDR10+ and not native Dolby Vision, a video of profile 8.1 or 10.1 is sent as
 * the HDR10+ it also is where the settings would rebuild it ("Send it as HDR10+ where the display takes
 * it": HDR10+ measured from the rebuilt picture): its own HDR10+ metadata, made for its HDR10 base layer,
 * describe it as it was graded. Where it is not rebuilt (the default), its base layer goes out with them
 * already. Not where the picture is mapped to the display, which HDR10+ cannot describe, nor where the
 * user chose its Dolby Vision or another output for the video; a video of profile 7 keeps its enhancement
 * layer, as before (no Dolby Vision is given up).
 */
constexpr DualVerdict DualVerdictOf(int setting,
                                    OutputChoice choice,
                                    int profile,
                                    int compatibility,
                                    bool nativeDV,
                                    bool hdr10Plus,
                                    bool rebuilt = false,
                                    bool mapped = false)
{
  if (!BaseLayerIsHdr10(profile, compatibility))
    return DualVerdict::BASE_LAYER;
  if (choice != OutputChoice::AUTOMATIC && choice != OutputChoice::DOLBY_VISION &&
      choice != OutputChoice::HDR10PLUS)
    return DualVerdict::OTHER_CHOICE;
  if (!nativeDV)
  {
    if (!hdr10Plus || (profile != 8 && profile != 10) || choice == OutputChoice::DOLBY_VISION)
      return DualVerdict::DISPLAY;
    if (mapped)
      return DualVerdict::MAPPED;
    if (choice == OutputChoice::HDR10PLUS)
      return DualVerdict::HDR10PLUS_CHOSEN;
    return rebuilt ? DualVerdict::HDR10PLUS_DISPLAY : DualVerdict::BASE_LAYER_HDR10PLUS;
  }
  if (!hdr10Plus)
    return DualVerdict::DISPLAY;
  if (choice == OutputChoice::HDR10PLUS)
    return DualVerdict::HDR10PLUS_CHOSEN;
  if (choice == OutputChoice::DOLBY_VISION)
    return DualVerdict::DOLBY_VISION_CHOSEN;
  return setting == static_cast<int>(DualHdr::HDR10PLUS) ? DualVerdict::HDR10PLUS
                                                         : DualVerdict::DOLBY_VISION;
}

//! Hades: a file that carries the picture twice, as a video stream with Dolby Vision of its own and one
//! of HDR10 or HDR10+ without it (CDVDDemuxFFmpeg::ChooseHdrStream()): which of the two plays
enum class TwoStreams
{
  KODI, //!< the one Kodi opens: the display takes neither, or HDR10+ only and that stream has none
  DOLBY_VISION, //!< the Dolby Vision stream
  HDR10PLUS, //!< the HDR10+ stream
};

/*!
 * \brief Hades: which of the two streams of such a file plays
 * \param setting videoscreen.hadesdualhdr (DualHdr), as for one stream with both
 * \param nativeDV, hdr10Plus what the display takes, as for one stream with both (DualVerdictOf())
 * \param hdr10PlusSeen the first packets of the other stream carry HDR10+ metadata (it is HDR10+, not
 *        only HDR10)
 *
 * On a display that takes both, the setting chooses, as for one stream with both, HDR10+ only where that
 * stream has HDR10+ metadata (an HDR10 picture alone is not what it asks for). On a display that takes
 * one of the two, that one: the stream's own Dolby Vision natively, or its own HDR10+ metadata, rather
 * than the other one made into it. Anywhere else, the stream Kodi opens.
 */
constexpr TwoStreams TwoStreamsOf(int setting, bool nativeDV, bool hdr10Plus, bool hdr10PlusSeen)
{
  if (nativeDV && hdr10Plus)
    return setting == static_cast<int>(DualHdr::HDR10PLUS) && hdr10PlusSeen
               ? TwoStreams::HDR10PLUS
               : TwoStreams::DOLBY_VISION;
  if (nativeDV)
    return TwoStreams::DOLBY_VISION;
  if (hdr10Plus && hdr10PlusSeen)
    return TwoStreams::HDR10PLUS;
  return TwoStreams::KODI;
}

//! Hades: TwoStreamsOf() depends on whether the other stream has HDR10+ metadata (its first packets are
//! then read before the streams open)
constexpr bool TwoStreamsNeedHdr10Plus(int setting, bool nativeDV, bool hdr10Plus)
{
  return TwoStreamsOf(setting, nativeDV, hdr10Plus, true) !=
         TwoStreamsOf(setting, nativeDV, hdr10Plus, false);
}

//! Hades: the stream of the two that plays (their ids; -1: the one Kodi opens)
constexpr int TwoStreamsPick(TwoStreams verdict, int dolbyVision, int hdr10)
{
  return verdict == TwoStreams::DOLBY_VISION ? dolbyVision
         : verdict == TwoStreams::HDR10PLUS  ? hdr10
                                             : -1;
}

//! Hades: the verdict, for the log
inline const char* TwoStreamsText(TwoStreams verdict)
{
  switch (verdict)
  {
    case TwoStreams::DOLBY_VISION:
      return "the Dolby Vision stream plays";
    case TwoStreams::HDR10PLUS:
      return "the HDR10+ stream plays";
    default:
      return "the stream Kodi opens plays";
  }
}

//! Hades: the video is sent as the HDR10+ it also is (CDVDStreamInfo::doviHdr10PlusWins)
constexpr bool Hdr10PlusWins(DualVerdict verdict)
{
  return verdict == DualVerdict::HDR10PLUS || verdict == DualVerdict::HDR10PLUS_CHOSEN ||
         verdict == DualVerdict::HDR10PLUS_DISPLAY;
}

//! Hades: the verdict for the log
inline std::string DualVerdictText(
    DualVerdict verdict, int profile, int compatibility, bool nativeDV, bool hdr10Plus)
{
  const std::string setting = "\"With Dolby Vision and HDR10+ in one video\" (videoscreen.hadesdualhdr)";
  const std::string asHdr10Plus = "its base layer, the HDR10 picture, with its own HDR10+ metadata, "
                                  "picture by picture; its Dolby Vision (its RPU and any enhancement "
                                  "layer) is left aside";
  switch (verdict)
  {
    case DualVerdict::DOLBY_VISION:
      return "sent as Dolby Vision, as " + setting + " says (the default); its HDR10+ metadata are left aside";
    case DualVerdict::DOLBY_VISION_CHOSEN:
      return "sent as Dolby Vision, as the user chose for this video; its HDR10+ metadata are left aside";
    case DualVerdict::HDR10PLUS:
      return "sent as HDR10+, as " + setting + " says: " + asHdr10Plus;
    case DualVerdict::HDR10PLUS_CHOSEN:
      return "sent as HDR10+, as the user chose for this video: " + asHdr10Plus;
    case DualVerdict::DISPLAY:
      return std::string("the display does not take both (native Dolby Vision: ") +
             (nativeDV ? "yes" : "no") + "; HDR10+ that can be sent: " + (hdr10Plus ? "yes" : "no") +
             "): it plays as before, whatever " + setting + " says";
    case DualVerdict::BASE_LAYER:
      return "its base layer is not HDR10 (profile " + std::to_string(profile) + ", compatibility " +
             std::to_string(compatibility) + "): it plays as before, as Dolby Vision";
    case DualVerdict::OTHER_CHOICE:
      return "another output was chosen for this video, which stands; " + setting + " does not apply";
    case DualVerdict::HDR10PLUS_DISPLAY:
      return "the display takes HDR10+ and not native Dolby Vision: sent as HDR10+, " +
             asHdr10Plus +
             ", rather than rebuilt with HDR10+ measured from the picture (\"Send it as HDR10+ "
             "where the display takes it\"): its own HDR10+ metadata describe its base layer as "
             "it was graded";
    case DualVerdict::BASE_LAYER_HDR10PLUS:
      return "the display takes HDR10+ and not native Dolby Vision: it plays as before, its base "
             "layer, the HDR10 picture, with its own HDR10+ metadata (it is not rebuilt)";
    case DualVerdict::MAPPED:
      return "the display takes HDR10+ and not native Dolby Vision, and Dolby Vision rebuilt as "
             "HDR10 is mapped to the display (videoscreen.hadesdvhdr10map), which HDR10+ metadata "
             "cannot describe: it plays as before, rebuilt and mapped";
  }
  return "";
}

/*!
 * \brief Hades: whether a stream that opens is measured as Dolby Vision in place of its own
 *        metadata (OutputChoice::MEASURED): its decoder leaves its RPU and its enhancement layer
 *        aside, and makes the metadata of each picture as for HDR10 measured as Dolby Vision
 * \param ownDolbyVision the stream's Dolby Vision is its own: not made from its HDR10+ metadata
 *        nor measured already (CDVDStreamInfo::doviFromHdr10Plus, doviMeasured)
 */
constexpr bool MeasuredInPlaceOfOwn(OutputChoice choice,
                                    int profile,
                                    int compatibility,
                                    bool ownDolbyVision)
{
  return choice == OutputChoice::MEASURED && ownDolbyVision &&
         BaseLayerIsHdr10(profile, compatibility);
}

/*!
 * \brief Whether a Dolby Vision stream is one that is reconstructed and sent as HDR10 where it
 *        is not sent natively
 *
 * One whose base layer is no picture by itself (BaseLayerIsNoPicture()), whatever the setting of
 * the conversion says (NO_PICTURE_ONLY where it is off), and not where the user chose Kodi's own
 * output for the video (NEVER). Every other stream is played as before; a stream of profile 7
 * with an enhancement layer is reconstructed too when the setting says so. Never what is kept from
 * the Dolby Vision renderer anyway: software decoding, interlaced or stereoscopic video.
 */
constexpr bool ConversionEligible(ConversionSetting setting,
                                  int profile,
                                  int compatibility,
                                  bool enhancementLayer,
                                  bool softwareProbe,
                                  bool interlaced,
                                  bool stereo)
{
  if (setting == ConversionSetting::NEVER || softwareProbe || interlaced || stereo)
    return false;
  return setting == ConversionSetting::EVERY || BaseLayerIsNoPicture(profile, compatibility) ||
         (setting == ConversionSetting::ALSO_ENHANCEMENT && profile == 7 && enhancementLayer);
}

/*!
 * \brief Hades: whether a Dolby Vision stream is reconstructed and sent as HDR10 for Dolby Vision
 *        sent as HDR10+ (videoscreen.hadesdvashdr10plus), besides those that ConversionEligible()
 *        takes
 *
 * hdr10Plus: the setting is on and the display takes HDR10+ (CWinSystemGbmGLESContext::
 * DVPlusPossible()). Then a stream of profile 8.1 or 10.1 (its base layer the HDR10 version of its
 * film, BaseLayerIsHdr10(), and no enhancement layer) is reconstructed too, so that the HDR10+ metadata
 * measured from the picture go out with it (and its scenes are those of its RPU); before, it
 * played its base layer as HDR10. A stream of profile 7 follows the setting of the enhancement
 * layer as before (ALSO_ENHANCEMENT); nothing while the conversion is off (NEVER), and never what
 * is kept from the Dolby Vision renderer anyway.
 */
constexpr bool ConversionEligibleForHDR10Plus(bool hdr10Plus,
                                              ConversionSetting setting,
                                              int profile,
                                              int compatibility,
                                              bool enhancementLayer,
                                              bool softwareProbe,
                                              bool interlaced,
                                              bool stereo)
{
  return hdr10Plus && setting != ConversionSetting::NEVER &&
         setting != ConversionSetting::NO_PICTURE_ONLY && !softwareProbe && !interlaced &&
         !stereo && (profile == 8 || profile == 10) && BaseLayerIsHdr10(profile, compatibility) &&
         !enhancementLayer;
}

//! Hades: what goes out with a picture of a Dolby Vision stream rebuilt for output as HDR10, and
//! why (RebuiltHdr10PlusOf())
enum class RebuiltHdr10Plus
{
  SETTING, //!< HDR10+, as videoscreen.hadesdvashdr10plus says
  CHOSEN, //!< HDR10+, as the user chose for the video (OutputChoice::REBUILT_HDR10PLUS)
  SETTING_OFF, //!< HDR10: that setting, or videoscreen.hadesdvashdr10 that it is under, is off
  CHOSEN_HDR10, //!< HDR10, as the user chose for the video (OutputChoice::REBUILT_HDR10)
  DISPLAY, //!< HDR10: the display does not declare HDR10+, or its driver cannot send it
  MAPPED, //!< HDR10: the picture is mapped to the display (HDR10+ describes it as it was mastered)
};

/*!
 * \brief Hades: whether a picture of a Dolby Vision stream rebuilt for output as HDR10 goes out as
 *        HDR10+ (dynamic metadata that Hades measures from the rebuilt picture, dvbridge_dvplus.h)
 *        or as plain HDR10
 * \param choice the output chosen for the video
 * \param setting videoscreen.hadesdvashdr10plus is on, and so is videoscreen.hadesdvashdr10 that it
 *        is under (the settings window greys it out while that is off)
 * \param display the display declares HDR10+ and its driver can send it (HDR10PLUS_VSIF:
 *        CWinSystemGbm::HDR10PlusOutputVersion())
 * \param mapped the picture is mapped to the display (videoscreen.hadesdvhdr10map)
 *
 * The choice for the video stands for the setting: REBUILT_HDR10 is plain HDR10 and
 * REBUILT_HDR10PLUS is HDR10+, whatever the setting says. Every other choice follows the setting,
 * as before 1.0 RC7 (AUTOMATIC, and HDR10 as it was kept for a file then). HDR10+ only where the
 * display takes it and the picture is not mapped to it: where the user chose it and it cannot be
 * had, plain HDR10, and the log says why.
 */
constexpr RebuiltHdr10Plus RebuiltHdr10PlusOf(OutputChoice choice,
                                              bool setting,
                                              bool display,
                                              bool mapped)
{
  if (choice == OutputChoice::REBUILT_HDR10)
    return RebuiltHdr10Plus::CHOSEN_HDR10;
  const bool chosen = choice == OutputChoice::REBUILT_HDR10PLUS;
  if (!chosen && !setting)
    return RebuiltHdr10Plus::SETTING_OFF;
  if (!display)
    return RebuiltHdr10Plus::DISPLAY;
  if (mapped)
    return RebuiltHdr10Plus::MAPPED;
  return chosen ? RebuiltHdr10Plus::CHOSEN : RebuiltHdr10Plus::SETTING;
}

//! Hades: the rebuilt picture goes out as HDR10+ (RebuiltHdr10PlusOf())
constexpr bool RebuiltHdr10PlusSent(RebuiltHdr10Plus verdict)
{
  return verdict == RebuiltHdr10Plus::SETTING || verdict == RebuiltHdr10Plus::CHOSEN;
}

/*!
 * \brief Hades: whether "Dolby Vision as HDR10+" (OutputChoice::REBUILT_HDR10PLUS) is offered for a
 *        Dolby Vision video: it can be rebuilt for output as HDR10 (the display takes HDR10, and
 *        the reconstruction has not failed in this video), the display takes HDR10+, and the
 *        picture is not mapped to it, where HDR10+ is never sent (RebuiltHdr10PlusOf()). Where it
 *        is not offered, the setting cannot send HDR10+ either: "Dolby Vision as HDR10" is then
 *        what any choice of the two would give.
 */
constexpr bool RebuiltHdr10PlusOffered(bool conversion, bool display, bool mapped)
{
  return conversion && display && !mapped;
}

/*!
 * \brief Hades: the value that the list of "Dolby Vision output (this video)" shows a choice as
 *
 * The list offers REBUILT_HDR10 ("Dolby Vision as HDR10") and, where it is offered,
 * REBUILT_HDR10PLUS ("Dolby Vision as HDR10+"). HDR10, as it was kept for a file before 1.0 RC7, is
 * not in it: it is shown as the value that gives what it gives now (RebuiltHdr10PlusOf()):
 * REBUILT_HDR10PLUS where that is offered and the setting is on, REBUILT_HDR10 otherwise. Every
 * other choice is shown as itself.
 * \param offered RebuiltHdr10PlusOffered() for the video
 * \param setting as RebuiltHdr10PlusOf() takes it
 */
constexpr OutputChoice ListedOutputChoiceOf(OutputChoice choice, bool offered, bool setting)
{
  if (choice != OutputChoice::HDR10)
    return choice;
  return offered && setting ? OutputChoice::REBUILT_HDR10PLUS : OutputChoice::REBUILT_HDR10;
}

//! Hades: the verdict for the log: what goes out, and who decided it (the setting or the user, for
//! this video)
inline std::string RebuiltHdr10PlusText(RebuiltHdr10Plus verdict, OutputChoice choice)
{
  const std::string setting =
      "\"Send it as HDR10+ where the display takes it\" (videoscreen.hadesdvashdr10plus)";
  const std::string kept =
      choice == OutputChoice::HDR10
          ? " (the output kept for this file, \"Dolby Vision as HDR10\" as it was chosen "
            "before 1.0 RC7, follows that setting)"
          : "";
  const std::string asked =
      choice == OutputChoice::REBUILT_HDR10PLUS
          ? ", although the user chose \"Dolby Vision as HDR10+\" for this video"
          : "";
  switch (verdict)
  {
    case RebuiltHdr10Plus::SETTING:
      return "as HDR10+, as " + setting + " says" + kept;
    case RebuiltHdr10Plus::CHOSEN:
      return "as HDR10+, as the user chose for this video (\"Dolby Vision as HDR10+\"), whatever " +
             setting + " says";
    case RebuiltHdr10Plus::SETTING_OFF:
      return "as HDR10, as the settings say: " + setting +
             " is off, or \"Dolby Vision as HDR10 when needed\" that it is under" + kept;
    case RebuiltHdr10Plus::CHOSEN_HDR10:
      return "as HDR10, as the user chose for this video (\"Dolby Vision as HDR10\"), whatever " +
             setting + " says";
    case RebuiltHdr10Plus::DISPLAY:
      return "as HDR10, not as HDR10+: the display does not declare HDR10+, or its driver cannot "
             "send it (HDR10PLUS_VSIF)" +
             asked;
    case RebuiltHdr10Plus::MAPPED:
      return "as HDR10, not as HDR10+: the picture is mapped to the display (\"Adapt Dolby "
             "Vision to my display (projectors)\", System > Dolby Vision), and HDR10+ describes the "
             "picture as it was mastered" +
             asked;
  }
  return "";
}

/*!
 * \brief Hades: the base layer of a Dolby Vision stream is known to be a picture by itself: the
 *        record of the stream gives its profile, and it is not one whose base layer is no picture
 *        (BaseLayerIsNoPicture()). A stream whose profile is not known (0) is not taken to be one.
 */
constexpr bool BaseLayerIsKnownPicture(int profile, int compatibility)
{
  return profile > 0 && !BaseLayerIsNoPicture(profile, compatibility);
}

//! Hades: the transfers of a base layer (BaseLayerTransferOf()), the values of DVBRIDGE_BASE_* of
//! the bridge (tools/dvbridge/dvbridge_render.h)
constexpr int BASE_LAYER_PQ = 0;
constexpr int BASE_LAYER_SDR = 1;
constexpr int BASE_LAYER_HLG = 2;
//! Hades: an HLG picture sent as Dolby Vision (HlgAsDolbyVisionFor()): drawn to ST 2084 by the
//! bridge, with an RPU of profile 8.1 (DVBRIDGE_BASE_HLG_TO_PQ)
constexpr int BASE_LAYER_HLG_TO_PQ = 3;

/*!
 * \brief Hades: the transfer of the base layer of a Dolby Vision stream, as the record of the
 *        stream says it: SDR, in Recommendation ITU-R BT.1886, where its base layer signal
 *        compatibility is 2 (profiles 8.2, 9.2 and 10.2); HLG where it is 4 (profiles 8.4, 10.4
 *        and 20.4); otherwise SMPTE ST 2084, or what the compatibility does not say
 *
 * ETSI GS CCM 001 composes a base layer in BT.1886 at 14 bits and converts the picture to SMPTE ST
 * 2084 (clause 5.5). It does not name one in HLG: the bridge composes that as one in ST 2084 where
 * the RPU of the picture declares its HDR picture in ST 2084 (RpuDeclaresPq()), and no other
 * (BaseLayerComposable()). Without this, either would come out as if the base layer were in PQ:
 * the bridge has libplacebo compose them so (pl_render_params.dovi_ccm_bl_transfer) or not at all.
 * A stream whose profile is not known (0) is not taken to be either.
 */
constexpr int BaseLayerTransferOf(int profile, int compatibility)
{
  return profile <= 0         ? BASE_LAYER_PQ
         : compatibility == 2 ? BASE_LAYER_SDR
         : compatibility == 4 ? BASE_LAYER_HLG
                              : BASE_LAYER_PQ;
}

/*!
 * \brief Hades: whether the RPU of a picture declares its HDR picture in SMPTE ST 2084 at
 *        hdr_bit_depth, as ETSI GS CCM 001 sends one: signal_eotf 0xFFFF with its three
 *        parameters 0 (the values that table 3 of the clause gives those bytes) and
 *        signal_bit_depth equal to hdr_bit_depth (vdr_bit_depth of the RPU; clause 6.2.2)
 *
 * Read with FFmpeg's RPU parser, the RPU of Dolby's profile 8.4 sample and the static profile 8.4
 * RPU of dovi_tool (that of the iPhone 13) both declare so; the SDR-compatible profile 4 RPU of
 * dovi_tool's tests declares a gamma signal at 14 bits instead (signal_eotf 39322 with parameters).
 */
constexpr bool RpuDeclaresPq(unsigned int eotf,
                             unsigned int param0,
                             unsigned int param1,
                             unsigned long param2,
                             unsigned int signalBits,
                             unsigned int hdrBits)
{
  return eotf == 0xFFFF && param0 == 0 && param1 == 0 && param2 == 0 && signalBits == hdrBits;
}

/*!
 * \brief Hades: whether a picture of a stream whose base layer has that transfer
 *        (BaseLayerTransferOf()) can be composed: its base layer is not in HLG, or its RPU
 *        declares its HDR picture in SMPTE ST 2084 (RpuDeclaresPq())
 *
 * The reshaping of an RPU over a base layer in HLG takes the HLG signal to the HDR picture that the
 * RPU's metadata describe; where that is one in ST 2084 the picture is composed as one over a base
 * layer in ST 2084 (clause 5.4: the samples at hdr_bit_depth, nothing converted after them). Of any
 * other, nothing says how it is composed: such a picture is never drawn natively nor reconstructed
 * for output as HDR10, and Kodi plays it from its base layer, as HLG (VideoPicture::doviBaseRefused).
 */
constexpr bool BaseLayerComposable(int transfer, bool declaresPq)
{
  return transfer != BASE_LAYER_HLG || declaresPq;
}

/*!
 * \brief Hades: whether a picture of a stream that is reconstructed and sent as HDR10, when nothing
 *        reconstructed can be shown for it, is shown from its base layer by Kodi's own way
 *
 * Nothing reconstructed can be shown when the picture comes without its Dolby Vision metadata or
 * its reconstruction fails, and no picture reconstructed earlier may stand in for it
 * (ConversionRepeats()): the first pictures of a stream may come without their metadata, and so
 * may those after a seek in a stream of two tracks, until the enhancement layer starts again.
 * Without this, nothing of the video was drawn for them. The base layer is shown only where it is
 * the picture that the output is set up for: a picture by itself (BaseLayerIsKnownPicture()) coded
 * with the PQ transfer in BT.2020, sent as it is to the HDR10 output that the reconstruction set
 * up; and not where the reconstruction is mapped to the display (projectors), whose base layer
 * would go out unmapped. Never profile 5, whose base layer would show wrong colours. (Hades: where
 * the reconstruction is mapped to SDR, the base layer is shown mapped there by the bridge, as a
 * picture that is not reconstructed is (PlainMappingEligible()), where the bridge can map it.)
 * \param baseIsPicture BaseLayerIsKnownPicture() of the stream (VideoPicture::doviBaseIsPicture)
 * \param pq the picture is coded with the PQ transfer
 * \param bt2020 ... in BT.2020 primaries
 * \param mapped the reconstruction is mapped to the display (dvbridge_hdr10_mapping::enabled)
 * \param baseMapped Hades: it is mapped to SDR, and the bridge can map the base layer there
 */
constexpr bool ConversionShowsBase(
    bool baseIsPicture, bool pq, bool bt2020, bool mapped, bool baseMapped = false)
{
  return baseIsPicture && pq && bt2020 && (!mapped || baseMapped);
}

/*!
 * \brief Hades: whether the last picture that was reconstructed whole is shown again in place of
 *        one that could not be reconstructed (it came without its metadata, or its reconstruction
 *        failed)
 *
 * Within the same run of the stream, as native output does with such a picture: a picture or a
 * few without their metadata are a still of the one before them, not a change of the grade. After
 * a seek (another run: the decoder was flushed, VideoPicture::doviSourceEpoch), that picture is of
 * another place in the film: the base layer is shown where it can be (ConversionShowsBase()), else
 * that last picture all the same, which is better than nothing (profile 5).
 * \param sameRun the picture is of the run of the stream that the last reconstructed one was of
 *        (the decoder tells the runs apart in a stream with an enhancement layer; in any other
 *        stream every picture counts as of the same run)
 * \param showsBase ConversionShowsBase() of the picture
 */
constexpr bool ConversionRepeats(bool sameRun, bool showsBase)
{
  return sameRun || !showsBase;
}

/*!
 * \brief Hades: what follows where the reconstruction of a Dolby Vision stream is given up in a video
 *        (ConversionFailed(): two seconds of film of pictures that could not be reconstructed, an
 *        output that did not take what they were rebuilt for)
 *
 * Where its base layer is a picture by itself (BaseLayerIsKnownPicture(): HDR10, SDR or HLG), the
 * video plays as Kodi plays it, from that picture. Where it is not (profile 5, profile 10 and 20
 * with compatibility 0: IPTPQc2 with reshaping) or that is not known, Kodi's way would show the base
 * layer in the wrong colours (green and purple) for the rest of the video, the colours that the
 * choice of output never offers for such a stream (OutputChoiceOffered()): the bridge is kept, the
 * last picture rebuilt stays where nothing else is, the base layer is never drawn, and the video
 * stops with a notification, the place kept. Neither a picture in false colours nor a video that
 * goes on as a still or a black screen.
 * \param profile the profile of the stream (0 where it is not known)
 * \param compatibility its base layer signal compatibility
 */
enum class ConversionGivenUp
{
  AS_KODI_PLAYS_IT, //!< the base layer, a picture by itself, drawn by Kodi's own way
  STOPPED, //!< the video stops: no picture of it can be shown in its colours
};

constexpr ConversionGivenUp ConversionGivenUpOf(int profile, int compatibility)
{
  return BaseLayerIsKnownPicture(profile, compatibility) ? ConversionGivenUp::AS_KODI_PLAYS_IT
                                                         : ConversionGivenUp::STOPPED;
}

/*!
 * \brief Hades: whether the base layer of a picture is never shown by itself, in any way of drawing
 *        (VideoPicture::doviBaseNever)
 *
 * For a stream set up for native output or for the reconstruction. Where its base layer is no
 * picture by itself (BaseLayerIsNoPicture()), a picture that comes without its metadata (RPU) is
 * drawn as the last one that had them, or not at all where none had: the last one drawn stays. A
 * stream that goes on without them plays on: after 12 pictures it is composed without what those
 * metadata say of their scene, and where they do not come back it leaves native output for the
 * ordinary one of such a stream, rebuilt, and says that its colours are approximate
 * (CDVDVideoCodecFFmpeg::CheckNativeDVPicture(), MetadataMissing()).
 * Before, its decoder said after 12 such pictures that they were HDR10, and in an output mode for
 * native output the first of them already went to Kodi's own way: green and purple.
 *
 * But for one of profile 5 or 10 of which no RPU was ever read, and whose pictures say themselves
 * that they are what HDR10 is (YCbCr of BT.2020, PQ, limited range), which none in IPTPQc2 says: a
 * video coded again as HDR10 whose file kept the record of its source. It plays as that, as before.
 * \param rpuRead an RPU of the stream was read since its decoder opened
 * \param saysHdr10 what the picture says of its own colours
 */
constexpr bool BaseLayerNeverShown(int profile, int compatibility, bool rpuRead, bool saysHdr10)
{
  return BaseLayerIsNoPicture(profile, compatibility) &&
         (profile == 20 || rpuRead || !saysHdr10);
}

/*!
 * \brief Hades: what CWinSystemGbmGLESContext::RenderDVConversion() returns where nothing of the
 *        picture was to be drawn into the window in this frame
 *
 * The framebuffer bound is not the window's (a capture of the video), or no part of the picture
 * lies in the window (a video window of no size, or moved out of the screen; the window as it is
 * being changed). Nothing failed: such a frame is not counted towards giving the reconstruction up
 * (ConversionGiveUpCount), and it is less than 0, as the -1 of a picture not drawn, for every
 * other reader.
 */
constexpr int CONVERSION_NOT_ASKED = -2;

/*!
 * \brief Hades: the count after which CLinuxRendererGLES::Render() gives the reconstruction of a
 *        video up (ConversionFailed()): two seconds of film of pictures in a row that were not
 *        drawn rebuilt
 *
 * A picture drawn again (paused) counts once; one for which the last picture rebuilt is shown
 * counts (it was not rebuilt). A picture rebuilt begins the count again. A frame with nothing to
 * draw into the window (CONVERSION_NOT_ASKED: a capture, a video window of no size, the window
 * being changed) neither counts nor begins it again: it says nothing of whether the pictures can
 * be rebuilt, and a video whose base layer is no picture by itself stops where they cannot
 * (ConversionGivenUpOf()).
 */
class ConversionGiveUpCount
{
public:
  static constexpr unsigned int FAILURES = 48;
  /*!
   * \param drawn what RenderDVConversion() returned: 1 this picture, 0 the one before it, less
   *        than 0 nothing (CONVERSION_NOT_ASKED: nothing was to be drawn)
   * \param serial of the picture (VideoPicture::doviSerial)
   * \return true once, with the picture after which the reconstruction is given up
   */
  constexpr bool Drawn(int drawn, unsigned int serial)
  {
    if (drawn == 1)
    {
      Reset();
      return false;
    }
    if (drawn == CONVERSION_NOT_ASKED || serial == m_failedSerial)
      return false;
    m_failedSerial = serial;
    return ++m_failures == FAILURES;
  }
  //! a new configuration of the renderer
  constexpr void Reset()
  {
    m_failures = 0;
    m_failedSerial = 0;
  }
  constexpr unsigned int Failures() const { return m_failures; }

private:
  unsigned int m_failures = 0;
  unsigned int m_failedSerial = 0;
};

/*!
 * \brief Hades: whether the bridge is asked for the whole frame of a picture that the renderer is
 *        to draw as a field (Kodi deinterlacing in the renderer: RENDER_FLAG_TOP, _BOT)
 *
 * The bridge draws whole frames only. Where the base layer of the stream is a picture by itself,
 * not, as before: that base layer is drawn by Kodi a field at a time, and the reconstruction is
 * given up after two seconds of film (RendererFailureReason()). Where it is not (profile 5, 10 and
 * 20 with compatibility 0), nothing but the reconstruction shows it in its colours, and giving it
 * up stops the video (ConversionGivenUpOf()): the frame is rebuilt whole, as a progressive one (a
 * frame that holds two fields would be drawn woven, in its colours).
 * \param field the renderer is asked for a field of the picture
 * \param baseIsPicture its base layer is a picture by itself (VideoPicture::doviBaseIsPicture)
 */
constexpr bool ConversionDrawsWhole(bool field, bool baseIsPicture)
{
  return !field || !baseIsPicture;
}

//! Hades: why the reconstruction of a Dolby Vision stream is given up in a video (ConversionFailed())
enum class ConversionGiveUpCause
{
  //! two seconds of film of pictures that the bridge did not rebuild (CLinuxRendererGLES::Render(),
  //! ConversionGiveUpCount); the line names what the last one ran into
  PICTURES,
  //! the output did not take the signalling of the picture rebuilt for it, and it cannot be rebuilt
  //! for what the output takes (Configure(), the decoder after ConversionHdr10Refused())
  OUTPUT,
  //! the bridge cannot be set up on this graphics driver (CDVBridgeGLES::InitializeConversion()):
  //! no picture of the video can be rebuilt
  GPU,
};

//! Hades: ... said in the line of kodi.log
constexpr const char* ConversionGiveUpCauseText(ConversionGiveUpCause cause)
{
  switch (cause)
  {
    case ConversionGiveUpCause::OUTPUT:
      return "the output did not take the signalling of the picture rebuilt for it";
    case ConversionGiveUpCause::GPU:
      return "the bridge cannot be set up on this graphics driver";
    case ConversionGiveUpCause::PICTURES:
      break;
  }
  return "its pictures could not be rebuilt for two seconds of film";
}

//! Hades: the notification of a video stopped for that cause (ConversionGivenUpOf()): Kodi's string
//! and Estuary's, each saying the cause
struct ConversionStoppedText
{
  int kodi;
  int estuary;
};
constexpr ConversionStoppedText ConversionStoppedTextOf(ConversionGiveUpCause cause)
{
  switch (cause)
  {
    case ConversionGiveUpCause::OUTPUT:
      return {63842, 55842};
    case ConversionGiveUpCause::GPU:
      return {63843, 55843};
    case ConversionGiveUpCause::PICTURES:
      break;
  }
  return {63841, 55841};
}

//! Hades: what the picture of a Dolby Vision stream that is not sent natively is reconstructed for
enum class ConversionTarget
{
  NONE, //!< it is not: played as Kodi plays it
  HDR10, //!< sent as HDR10 (ConversionEligible())
  SDR, //!< mapped to an output that takes no HDR10 (SdrConversionEligible())
};

/*!
 * \brief Hades: whether a Dolby Vision stream is reconstructed and mapped to SDR where the output
 *        takes no HDR10 (an SDR display, the panel of a laptop, a TV without HDR, or HDR turned
 *        off in the settings)
 *
 * One whose base layer is no picture by itself (BaseLayerIsNoPicture(): profile 5): played as
 * Kodi plays it, its colours are wrong (green and purple), and the reconstruction is the only
 * picture there is. And, where the tone mapping method of the video is that of a reference
 * display (IsReferenceToneMapMethod()), one whose base layer is the HDR10 version of the film
 * (BaseLayerIsHdr10(): profile 7, with a full or a minimal enhancement layer, 8.1 and 10.1): that
 * method maps the base layer with the static metadata of the stream, which is another grade than
 * the reconstruction and its metadata of each picture. Mapped the same way, the reconstruction is
 * the closer to the picture as it was graded (measured with the software bridge on the pictures
 * of a FEL test stream, against the reconstruction in double precision, with and without its
 * residual). With Kodi's own methods such a stream plays as before, its base layer tone mapped by
 * Kodi. It is mapped to that output (BT.709, the BT.1886 EOTF, with the curve and the gamut
 * mapping of the mapping to a display; DVBRIDGE_HDR10_TARGET_SDR). Every other stream plays as
 * before. There is no setting for it beyond the method. Not where the user chose Kodi's own output
 * for the video (OutputChoice::KODI, which is not offered for profile 5), and never what is kept
 * from the Dolby Vision renderer anyway: software decoding, interlaced or stereoscopic video.
 * \param reference the tone mapping method of the video is that of a reference display
 */
constexpr bool SdrConversionEligible(OutputChoice choice,
                                     int profile,
                                     int compatibility,
                                     bool reference,
                                     bool softwareProbe,
                                     bool interlaced,
                                     bool stereo)
{
  return choice != OutputChoice::KODI && !softwareProbe && !interlaced && !stereo &&
         (BaseLayerIsNoPicture(profile, compatibility) ||
          (reference && BaseLayerIsHdr10(profile, compatibility)));
}

/*!
 * \brief Hades: whether a picture of a stream that was decoded to be reconstructed and mapped to
 *        SDR is reconstructed by the tone mapping method of its video now
 *
 * Always where its base layer is no picture by itself; one whose base layer is a picture by
 * itself, only with the method of a reference display. The method can be changed while the video
 * plays: with one of Kodi's own methods its base layer is tone mapped by Kodi, as
 * SdrConversionEligible() leaves such a stream with those methods.
 * \param baseIsPicture VideoPicture::doviBaseIsPicture
 * \param reference the tone mapping method of the video is that of a reference display
 */
constexpr bool SdrConversionHolds(bool baseIsPicture, bool reference)
{
  return !baseIsPicture || reference;
}

/*!
 * \brief Hades: the choice of the video that a 3D video is rebuilt by (ConversionTargetOf()), by
 *        the choice for 3D video (videoscreen.hades3dcolour, KODI::UTILS::STEREO3D::AsSdr())
 *
 * What the output signals for a 3D picture is decided by the choice for 3D video, over every
 * choice of the video but "As SDR" (CWinSystemGbmGLESContext::HdrAsSdr()). What its pictures are
 * rebuilt for is decided here by the same choice: where it sends SDR, every choice of the video
 * that would send HDR is taken as SDR. Decided apart, a choice of the video such as "Dolby Vision
 * as HDR10" rebuilt the pictures for HDR10, the output sent SDR, the reconstruction failed, and a
 * 3D film whose base layer is no picture by itself (profile 20) was drawn by Kodi's shaders in
 * false colours. Kodi's own output (KODI) rebuilds nothing, and stays.
 * \param stereoAsSdr the choice for 3D video sends this 3D video as SDR, on an output where HDR
 *        could be sent (CWinSystemGbmGLESContext::Stereo3DAsSdr() and HdrAsSdrChoosable())
 */
constexpr OutputChoice ChoiceFor3D(OutputChoice choice, bool stereoAsSdr)
{
  return stereoAsSdr && choice != OutputChoice::KODI ? OutputChoice::SDR : choice;
}

/*!
 * \brief Hades: what a stream is reconstructed for, by the output and what the stream is
 * \param hdr10Output the output takes HDR10 (Kodi's own HDR output is on and the display takes
 *        PQ), and the reconstruction has not failed in this video
 * \param sdrOutput the output takes no HDR10, and the reconstruction has not failed in this video
 * \param settings what the settings say of the conversion (ConversionSettingOf()), for HDR10 only
 * \param reference the tone mapping method of the video is that of a reference display, for SDR
 *        only (SdrConversionEligible())
 *
 * A stream whose base layer is no picture by itself is reconstructed wherever the output takes
 * HDR10, whatever the settings say, and mapped to SDR where it takes no HDR10; only the user's
 * choice of Kodi's own output for the video (not offered for it, OutputChoiceOffered()) keeps it
 * from either. Native output measured (MEASURED) is a choice for a base layer that is HDR10 only
 * (MeasuredInPlaceOfOwn()): for a stream of another kind (the choice made for another video stream
 * of the same file) the settings decide, as they decide its native output.
 */
constexpr ConversionTarget ConversionTargetOf(bool hdr10Output,
                                              bool sdrOutput,
                                              ConversionSetting settings,
                                              bool reference,
                                              OutputChoice choice,
                                              int profile,
                                              int compatibility,
                                              bool enhancementLayer,
                                              bool softwareProbe,
                                              bool interlaced,
                                              bool stereo,
                                              bool hdr10Plus = false)
{
  // (Hades: DOLBY_VISION, the choice for an HDR10+ stream, decides only whether it is made Dolby
  // Vision: what it then is follows the settings, as with AUTOMATIC)
  if ((choice == OutputChoice::MEASURED && !BaseLayerIsHdr10(profile, compatibility)) ||
      choice == OutputChoice::DOLBY_VISION)
    choice = OutputChoice::AUTOMATIC;
  // (Hades: SDR, the user's choice for the video, sends no HDR10 whatever the output takes: it is
  // mapped to SDR as on an output that takes no HDR10, where sdrOutput says it can be, the caller
  // asking that of an output that takes HDR10 too)
  if (choice == OutputChoice::SDR)
    hdr10Output = false;
  if (hdr10Output)
    return ConversionEligible(ConversionSettingFor(settings, choice), profile, compatibility,
                              enhancementLayer, softwareProbe, interlaced, stereo) ||
                   ConversionEligibleForHDR10Plus(hdr10Plus, ConversionSettingFor(settings, choice),
                                                  profile, compatibility, enhancementLayer,
                                                  softwareProbe, interlaced, stereo)
               ? ConversionTarget::HDR10
               : ConversionTarget::NONE;
  return sdrOutput && SdrConversionEligible(choice, profile, compatibility, reference,
                                            softwareProbe, interlaced, stereo)
             ? ConversionTarget::SDR
             : ConversionTarget::NONE;
}

/*!
 * \brief Hades: whether a picture that is not reconstructed (an HDR10 or HLG one, or the base layer
 *        of a Dolby Vision stream that is a picture by itself) is mapped to SDR by the bridge, as a
 *        reconstructed profile 5 one is, where the output takes no HDR
 *
 * Where the tone mapping method of the video is that of a reference display
 * (IsReferenceToneMapMethod()): the BT.2390 curve guided by the stream's HDR10 metadata, the
 * perceptual gamut mapping into BT.709, HDR reference white at the display's white
 * (dvbridge_sdr_mapping()). Kodi's own methods stay as they were. Only a picture whose colour the
 * bridge takes: BT.2020 primaries, the matrix of BT.2020 for non-constant luminance, and HLG, or PQ
 * with a peak that the metadata gives (the mastering display's white or the content's light level:
 * without either, the curve would have to guess); not interlaced, not stereoscopic, and never the
 * base layer of a stream whose base layer is no picture by itself (profile 5, which is
 * reconstructed instead).
 * \param sdrOutput the output takes no HDR (SupportsPlainMapping() of the window system), or
 *        (Hades) the picture goes out as SDR by the user's choice (HdrAsSdrFor(), the window
 *        system's PlainMappingChosen())
 * \param reference the method of the video is that of a reference display
 * \param baseNoPicture a Dolby Vision stream whose base layer is not known to be a picture by
 *        itself
 * \param peakKnown PQ: the HDR10 metadata gives a peak (UsablePeak())
 */
constexpr bool PlainMappingEligible(bool sdrOutput,
                                    bool reference,
                                    bool baseNoPicture,
                                    bool pq,
                                    bool hlg,
                                    bool bt2020,
                                    bool ncl,
                                    bool peakKnown,
                                    bool interlaced,
                                    bool stereo)
{
  return sdrOutput && reference && !baseNoPicture && bt2020 && ncl && (hlg || (pq && peakKnown)) &&
         !interlaced && !stereo;
}

//! Hades: the values of videoscreen.hadeshdrassdr, "Play HDR videos as SDR": which videos a display
//! that takes HDR is sent as SDR, by the user's choice (HdrAsSdrFor())
enum class HdrAsSdr
{
  NEVER = 0, //!< none: HDR goes out as HDR, as before (the default)
  HLG = 1, //!< HLG videos
  ALL = 2, //!< HLG, HDR10 and HDR10+ videos
};

/*!
 * \brief Hades: whether a picture goes out as SDR, by the user's choice, on an output that would
 *        send it with HDR signalling (videoscreen.hadeshdrassdr)
 *
 * For a display whose own mode for that HDR is worse than its SDR one (a TV that shows HLG badly, a
 * projector). The output takes the picture as it takes an SDR video: no HDR signalling (no
 * HDR_OUTPUT_METADATA, no HDR10+ InfoFrame), and the picture mapped to SDR. With the tone mapping
 * method of a reference display (the default) that is the bridge's mapping, the one of a display
 * without HDR (PlainMappingEligible(): the BT.2390 curve guided by the stream's metadata, to the
 * display that videoscreen.hadesdvsdrtarget says); with Kodi's own methods, Kodi's. HLG with HLG or
 * ALL, HDR10 and HDR10+ (PQ) with ALL. Never a picture of Dolby Vision: native, rebuilt, or measured
 * from HDR10, HDR10+ or HLG (the settings that make Dolby Vision of a video come first), nor a
 * picture whose transfer is neither PQ nor HLG.
 * \param setting the value of the setting (HdrAsSdr), as it was when the video started, NEVER where
 *        the output takes no HDR anyway (the window system's latch: nothing changes there)
 * \param dolbyVision the picture is of a Dolby Vision stream (VideoPicture::hdrType)
 * \param pq its transfer is ST 2084
 * \param hlg its transfer is ARIB STD-B67
 */
constexpr bool HdrAsSdrFor(int setting, bool dolbyVision, bool pq, bool hlg)
{
  return !dolbyVision &&
         ((hlg && (setting == static_cast<int>(HdrAsSdr::HLG) ||
                   setting == static_cast<int>(HdrAsSdr::ALL))) ||
          (pq && setting == static_cast<int>(HdrAsSdr::ALL)));
}

//! Hades: HdrAsSdrFor() of a video stream that opens, by what the stream says before its decoder is
//! open (VideoPlayer: the output it tells of for the change of mode, OutputOfStream(), is then that
//! of an SDR video); with the setting as the window system took it for this video
bool HdrAsSdrOfStream(bool dolbyVision, bool pq, bool hlg);

//! Hades: a luminance of the HDR10 metadata that the mapping can take as a peak: (0, 10000] cd/m2
constexpr bool UsablePeak(double nits)
{
  return nits > 0 && nits <= 10000;
}

//! Where such a picture goes in the window
struct ConversionPlace
{
  bool valid = false; //!< there is something to draw
  float srcX0 = 0, srcY0 = 0, srcX1 = 0, srcY1 = 0; //!< the part of the picture that is drawn
  int dstX = 0, dstY = 0, dstWidth = 0, dstHeight = 0; //!< ... and where, from the top left
};

/*!
 * \brief The place of a reconstructed picture, from the two rectangles that Kodi's renderer draws
 *        with (the part of the source that is shown, and where in the window, both from the top
 *        left)
 *
 * The destination is cut to the window, which a zoom reaches past, and the source is cut by the
 * same part; then the destination goes to whole pixels (the reconstruction is drawn into a
 * rectangle of pixels), which moves an edge by half a pixel at most.
 */
inline ConversionPlace PlaceConversion(float srcX1, float srcY1, float srcX2, float srcY2,
                                       float dstX1, float dstY1, float dstX2, float dstY2,
                                       int pictureWidth, int pictureHeight,
                                       int windowWidth, int windowHeight)
{
  ConversionPlace place;
  for (const float edge : {srcX1, srcY1, srcX2, srcY2, dstX1, dstY1, dstX2, dstY2})
  {
    if (!std::isfinite(edge))
      return place;
  }
  if (!(srcX2 - srcX1 >= 1) || !(srcY2 - srcY1 >= 1) || !(dstX2 - dstX1 >= 1) ||
      !(dstY2 - dstY1 >= 1) || pictureWidth < 1 || pictureHeight < 1 || windowWidth < 1 ||
      windowHeight < 1)
    return place;
  const float perX = (srcX2 - srcX1) / (dstX2 - dstX1);
  const float perY = (srcY2 - srcY1) / (dstY2 - dstY1);
  const auto width = static_cast<float>(windowWidth);
  const auto height = static_cast<float>(windowHeight);
  if (dstX1 >= width || dstY1 >= height || dstX2 <= 0 || dstY2 <= 0)
    return place; // outside the window
  if (dstX1 < 0)
  {
    srcX1 -= dstX1 * perX;
    dstX1 = 0;
  }
  if (dstY1 < 0)
  {
    srcY1 -= dstY1 * perY;
    dstY1 = 0;
  }
  if (dstX2 > width)
  {
    srcX2 -= (dstX2 - width) * perX;
    dstX2 = width;
  }
  if (dstY2 > height)
  {
    srcY2 -= (dstY2 - height) * perY;
    dstY2 = height;
  }
  place.srcX0 = std::clamp(srcX1, 0.0f, static_cast<float>(pictureWidth));
  place.srcY0 = std::clamp(srcY1, 0.0f, static_cast<float>(pictureHeight));
  place.srcX1 = std::clamp(srcX2, 0.0f, static_cast<float>(pictureWidth));
  place.srcY1 = std::clamp(srcY2, 0.0f, static_cast<float>(pictureHeight));
  place.dstX = static_cast<int>(std::lround(dstX1));
  place.dstY = static_cast<int>(std::lround(dstY1));
  place.dstWidth = static_cast<int>(std::lround(dstX2)) - place.dstX;
  place.dstHeight = static_cast<int>(std::lround(dstY2)) - place.dstY;
  place.valid = place.dstWidth >= 1 && place.dstHeight >= 1 && place.srcX1 - place.srcX0 >= 1 &&
                place.srcY1 - place.srcY0 >= 1;
  return place;
}

//! By the stream, the settings, and whether the display takes HDR10 at all (where it does not,
//! only a stream whose base layer is no picture by itself is reconstructed, and, Hades, one whose
//! base layer is HDR10 where the tone mapping method of the video is that of a reference display;
//! both mapped to SDR: ConversionTargetOf(); every other one is decoded and played as before). The
//! decoder then keeps the Dolby Vision metadata of the pictures and the enhancement layer also
//! without native output, and marks the pictures (VideoPicture::doviConvert, doviConvertSdr).
//! \param toneMapMethod Hades: the method of the video (ETONEMAPMETHOD: the video settings of the
//!        player, CProcessInfo::GetVideoSettings())
ConversionTarget ConversionTargetOf(const CDVDStreamInfo& stream, int toneMapMethod);
bool ConversionEligible(const CDVDStreamInfo& stream, int toneMapMethod);
//! Hades: the choice for 3D video sends this stream, a 3D one, as SDR on an output that takes HDR
//! (ChoiceFor3D(): what ConversionTargetOf() rebuilds it for), for what the decoder says of it
bool Stereo3DAsSdrOf(const CDVDStreamInfo& stream);
//! The renderer's question for a picture: it is one of such a stream, and the output still takes
//! what it was decoded for (HDR10, or SDR: VideoPicture::doviConvertSdr, and then, Hades, by the
//! tone mapping method of its video now: SdrConversionHolds()).
bool WantsConversion(const VideoPicture* picture, int toneMapMethod);
//! Such pictures could not be shown (the renderer says so): not tried again in this video. Hades:
//! where the base layer is no picture by itself, the video stops instead (ConversionGivenUpOf()),
//! saying why (cause).
void ConversionFailed(const char* reason, ConversionGiveUpCause cause);
//! Hades: ... it was given up in this video where its base layer is no picture by itself: the video
//! is stopping, and no renderer draws that base layer meanwhile (CLinuxRendererGLES::Render())
bool ConversionWithheld();
//! Hades: the output did not take HDR10 for a picture rebuilt for it: rebuilt for SDR from there on
//! where that can be (CWinSystemGbmGLESContext::RefuseDVConversionHdr10()), else as ConversionFailed()
void ConversionHdr10Refused(const char* reason);
//! Hades: ... it happened in this video (the decoder decides its stream's target again)
bool ConversionHdr10WasRefused();
//! Hades: what the renderer says when it gives the bridge's pictures of a video up
//! (ConversionFailed(), PlainMappingFailed()) where the last one it could not draw was a field:
//! Kodi then deinterlaces in the renderer and draws each field alone (RENDER_FLAG_TOP, _BOT), and
//! the bridge draws whole frames only; else what it says of itself (the line said "could not be
//! reconstructed" for those too)
constexpr const char* RendererFailureReason(bool field, const char* otherwise)
{
  return field ? "its pictures are drawn as fields (deinterlaced by the renderer), and the bridge "
                 "draws whole frames only"
               : otherwise;
}
//! Hades: the renderer's question for a picture that is not reconstructed (PlainMappingEligible()),
//! by the tone mapping method of its video (ETONEMAPMETHOD) and the output as it is now
bool WantsPlainMapping(const VideoPicture* picture, int toneMapMethod);
//! Such pictures could not be mapped (the renderer says so): not tried again in this video.
void PlainMappingFailed(const char* reason);
//! Hades: an HDR10 or HDR10+ picture that is not reconstructed is adapted to the display by the
//! bridge, as the settings say (videoscreen.hadeshdr10adapt; HDR10_ADAPT::Decide(), once per video):
//! mapped to its peak and sent as HDR10 told that peak (the window system's TakeHdr10AdaptMapping())
bool WantsHdr10Adapt(const VideoPicture* picture);

//! Hades: the choice of the user for the video that plays (any thread). Set before its video
//! stream is opened again (the video settings of the player), read when a video stream opens:
//! by VideoPlayer and the decoder factory, and by the decoder, which marks its pictures with it
//! (VideoPicture::doviNoNative). Back to AUTOMATIC when a new file starts (NewVideo()).
void SetOutputChoice(OutputChoice choice);
OutputChoice GetOutputChoice();
//! Hades: the value of the list of "Dolby Vision output (this video)" that the choice for the video
//! that plays is shown as (ListedOutputChoiceOf(), by what the display and the settings say now):
//! the video settings of the player
OutputChoice ListedOutputChoice();
//! Hades: a file is opened (VideoPlayer, after NewVideo(), before its input and streams open): the
//! output chosen for it before, if any (DVOutputMemory.h), is the choice for it again, until its
//! video stream says whether it still holds (KeptChoiceHolds(), in VideoStreamOpened())
void FileOpened(const std::string& path, const std::shared_ptr<const std::string>& directory);

/*!
 * \brief Hades: the file that opens goes out as SDR (OutputChoice::SDR), whatever was kept for it: the clip of a
 *        moving photo (pictures/MotionPhoto.h). Called after FileOpened(); it is not kept for the file, and it is
 *        checked as a choice kept is, when the video stream opens: an SDR clip plays as any other.
 */
void PlayFileAsSdr();
//! Hades: the choice for the video that plays is kept for its file (AUTOMATIC forgets it): the
//! video settings of the player, once the choice is taken
void KeepOutputChoice();
//! Hades: what the video that plays is, for the choice of its output (ChoiceSourceOf())
ChoiceSource ChoiceSourceNow();
//! Hades: the demuxer found HDR10+ metadata in the packets of the video stream that plays
//! (CDVDDemuxFFmpeg::ProbeHdr10Plus()), whether or not they are sent as Dolby Vision
void Hdr10PlusFound();
//! Hades: the demuxer found HDR10+ metadata of its own in the packets of a Dolby Vision video stream
//! (CDVDDemuxFFmpeg::ProbeDualHdr10Plus()), or the user chose another output for such a video: what it is
//! sent with now (DualVerdictOf(), as the settings, the choice of the video and the display say), told in
//! the log. Any thread.
DualVerdict DualHdr10PlusFound(int profile, int compatibility);
//! Hades: for TwoStreamsOf(), of a file with a Dolby Vision video stream and an HDR10+ one:
//! videoscreen.hadesdualhdr and what the display takes. Any thread.
void TwoStreamsDisplay(int& setting, bool& nativeDV, bool& hdr10Plus);
//! The video stream of the video that plays opened (VideoPlayer, each time it opens): its profile
//! and the compatibility of its base layer, for OutputChoiceAvailable()
void VideoStreamOpened(const CDVDStreamInfo& stream);
//! Whether a choice can be had now for the video that plays: AUTOMATIC always; HDR10 where the
//! display takes HDR10 and the conversion has not failed in this video; KODI where the stream's
//! base layer is a picture by itself (OutputChoiceOffered()). Hades: REBUILT_HDR10 as HDR10, and
//! REBUILT_HDR10PLUS where, besides, the display takes HDR10+ and the settings do not map the
//! picture to the display (RebuiltHdr10PlusOffered())
bool OutputChoiceAvailable(OutputChoice choice);
//! Native output can be had for the video that plays, in a mode that carries it (what AUTOMATIC
//! then gives): for the player's video settings
bool NativeOutputAvailable();
//! Hades: the video stream of the video that plays is 3D (a stereo mode that is not "mono", as
//! VideoStreamOpened() was given it): native output is never had for it, whatever the display takes
bool StreamIs3D();
//! Hades: whether a choice of the output of a video is one of native Dolby Vision, which a 3D
//! video never has (OutputChoiceAvailable()): its own Dolby Vision over its HDR10+, measured, or
//! made from HDR10+ or HLG
constexpr bool NativeChoice(OutputChoice choice)
{
  return choice == OutputChoice::DOLBY_VISION || choice == OutputChoice::MEASURED;
}
/*!
 * \brief Hades: "Play HDR10+ videos as Dolby Vision" (videoscreen.hadesdvfromhdr10plusmode)
 *
 * OFF (the default): an HDR10+ video goes out as HDR10+, or as HDR10 where the display has no HDR10+.
 * NO_HDR10PLUS: as native Dolby Vision where the display takes it and not HDR10+, what "on" did up to
 * 1.2.2 (the boolean videoscreen.hadesdvfromhdr10plus, taken over: Hdr10PlusModeFromOld()). ALWAYS: also
 * where the display takes HDR10+ (many TVs take both), by the user's preference. There the video's own
 * HDR10+ is the more faithful picture: the tone curve, the target display and the windows that the studio
 * chose do not carry over to Dolby Vision, so the help of the setting recommends NO_HDR10PLUS, and the
 * player information and kodi.log say what was done (Hdr10PlusAsDolbyVisionOver()).
 */
enum class Hdr10PlusMode
{
  OFF = 0,
  NO_HDR10PLUS = 1,
  ALWAYS = 2,
};
//! A value of the setting as a Hdr10PlusMode; any other value is OFF
constexpr Hdr10PlusMode Hdr10PlusModeOf(int value)
{
  return value == static_cast<int>(Hdr10PlusMode::NO_HDR10PLUS) ? Hdr10PlusMode::NO_HDR10PLUS
         : value == static_cast<int>(Hdr10PlusMode::ALWAYS)     ? Hdr10PlusMode::ALWAYS
                                                                 : Hdr10PlusMode::OFF;
}
//! The boolean of earlier builds as the setting takes it over (settings/SettingTakeOver.h): on was
//! "where the display has no HDR10+", and stays exactly that
inline int Hdr10PlusModeFromOld(bool on)
{
  return static_cast<int>(on ? Hdr10PlusMode::NO_HDR10PLUS : Hdr10PlusMode::OFF);
}
//! ... and the boolean kept for them: on for either value that sends HDR10+ as Dolby Vision (an
//! earlier build has no "always": it sends HDR10+ as Dolby Vision where the display has no HDR10+)
inline bool Hdr10PlusModeToOld(int mode)
{
  return Hdr10PlusModeOf(mode) != Hdr10PlusMode::OFF;
}
//! Hades: whether an HDR10+ stream is sent as native Dolby Vision, with metadata made from its HDR10+
//! metadata (videoscreen.hadesdvfromhdr10plusmode): the setting is not off, the user chose no other
//! output for the video, the display takes native Dolby Vision in a mode that carries it, and, unless
//! the setting is ALWAYS, the display is not sent HDR10+ (CHDRCapabilities::SupportsHDR10Plus()).
//! Asked by the demuxer when a stream's packets bring HDR10+ metadata and no RPU (CDVHdr10Plus).
bool Hdr10PlusAsDolbyVision();
//! Hades: what Hdr10PlusAsDolbyVision() decides on what it reads: with NO_HDR10PLUS never for a
//! display that takes HDR10+ (it declares HDR10+ and its driver sends the metadata of each frame,
//! CWinSystemGbm::GetDisplayHDRCapabilities()), which keeps the video's own dynamic metadata; with
//! ALWAYS also there
inline bool Hdr10PlusAsDolbyVisionFor(Hdr10PlusMode mode,
                                      bool nativeAllowed,
                                      bool nativeOutput,
                                      bool displayTakesHdr10Plus)
{
  return mode != Hdr10PlusMode::OFF && nativeAllowed && nativeOutput &&
         (mode == Hdr10PlusMode::ALWAYS || !displayTakesHdr10Plus);
}
/*!
 * \brief Hades: why Hdr10PlusAsDolbyVision() does not send an HDR10+ stream as native Dolby Vision, in the
 *        order it decides: "choice" (the user chose another output for the video than AUTOMATIC or
 *        DOLBY_VISION), "off" (videoscreen.hadesdvfromhdr10plusmode is off and the video has AUTOMATIC),
 *        "nodv" (no native Dolby Vision on this output in a mode that carries it: the reason of the
 *        output is CWinSystemGbm::NativeDVOutputReason()), "hdr10plus" (the setting is NO_HDR10PLUS and
 *        the display takes HDR10+, and gets the video's own; ALWAYS in the setting, or DOLBY_VISION for
 *        the video, "HDR output (this video)", sends it as Dolby Vision all the same); ""
 *        where it is sent so. The same verdict as Hdr10PlusAsDolbyVisionFor(), with its reason.
 * \param nativeOutput, displayTakesHdr10Plus as for Hdr10PlusAsDolbyVisionFor() (asked only where
 *        the choice and the setting want it)
 */
constexpr const char* Hdr10PlusAsDolbyVisionWhy(Hdr10PlusMode mode,
                                                OutputChoice choice,
                                                bool nativeOutput,
                                                bool displayTakesHdr10Plus)
{
  const bool chosen = choice == OutputChoice::DOLBY_VISION;
  if (!chosen && choice != OutputChoice::AUTOMATIC)
    return "choice";
  if (!chosen && mode == Hdr10PlusMode::OFF)
    return "off";
  if (!nativeOutput)
    return "nodv";
  if (!chosen && mode != Hdr10PlusMode::ALWAYS && displayTakesHdr10Plus)
    return "hdr10plus";
  return "";
}
/*!
 * \brief Hades: what sent an HDR10+ stream as native Dolby Vision to a display that takes HDR10+, where the
 *        video's own HDR10+ would be the more faithful picture: "always" (the setting is ALWAYS and the video
 *        has AUTOMATIC: the user's preference, said by the player information and kodi.log), "choice"
 *        (DOLBY_VISION chosen for the video: said by kodi.log), or "" (not sent as Dolby Vision, or the
 *        display does not take HDR10+, where Dolby Vision is the only way to keep the dynamic metadata)
 * \param mode, choice, nativeOutput, displayTakesHdr10Plus as for Hdr10PlusAsDolbyVisionWhy()
 */
constexpr const char* Hdr10PlusAsDolbyVisionOver(Hdr10PlusMode mode,
                                                 OutputChoice choice,
                                                 bool nativeOutput,
                                                 bool displayTakesHdr10Plus)
{
  if (!displayTakesHdr10Plus ||
      *Hdr10PlusAsDolbyVisionWhy(mode, choice, nativeOutput, displayTakesHdr10Plus) != '\0')
    return "";
  return choice == OutputChoice::DOLBY_VISION ? "choice" : "always";
}
//! Hades: Hdr10PlusAsDolbyVisionWhy() for the video that plays, as Hdr10PlusAsDolbyVision() last decided
//! it (once its demuxer found HDR10+ metadata); "" where it was sent so or nothing was decided yet. For
//! the player information; any thread.
std::string Hdr10PlusAsDolbyVisionWhyNow();
//! Hades: Hdr10PlusAsDolbyVisionOver() for the video that plays, as Hdr10PlusAsDolbyVision() last
//! decided it; "" where nothing was decided yet. For the player information; any thread.
std::string Hdr10PlusAsDolbyVisionOverNow();
//! Hades: what the Dolby Vision of the video that plays is made from where it is not its own, as the
//! player information names it (hades.dv.origin): "measured", "measuredauto", "measuredhlg",
//! "hdr10plus", or "" (its own, or none). For kodi.log's line of the picture settings; any thread.
std::string MadeDolbyVisionFromNow();
//! Hades: whether an HDR10 stream without HDR10+ or Dolby Vision metadata is sent as native Dolby
//! Vision, with metadata that Hades measures from the picture as it plays
//! (videoscreen.hadesdvfromhdr10, dvbridge_measured.h): the setting is on, the user chose no other
//! output for the video, and the display takes native Dolby Vision in a mode that carries it.
bool Hdr10AsDolbyVision();
//! Hades: whether an HLG stream is sent as native Dolby Vision, converted to PQ and measured from
//! the
//! picture (videoscreen.hadeshlgasdv, HlgAsDolbyVisionFor()): the setting says on, or says
//! automatic
//! and this output cannot send HLG; the user chose no other output for the video; and the display
//! takes native Dolby Vision in a mode that carries it. Said once in the log, with the reason.
bool HlgAsDolbyVision();
//! Hades: the measurement of pictures on the GPU (dvbridge_measure.h) could not be set up
//! (CWinSystemGbmGLESContext::DVMeasureReady(), render thread); it stays so until Kodi starts again
void MeasurementFailed();
//! ... whether it could not (any thread; false until it was tried and failed)
bool MeasurementUnavailable();
//! Hades: whether a picture of HDR10+ sent as Dolby Vision that has no statistics of its own is
//! filled with a level 1 block measured from the picture (CDVHdr10PlusFill): the expert switch is
//! on (<video><dvhdr10plusfill>, m_videoDVHdr10PlusFill) and the measurement is not known to be
//! unavailable (MeasurementUnavailable()). Where it is, nothing is filled, as before the filling:
//! the decoder gives such a picture the metadata made last, as a repeated RPU (twelve in a row and
//! the stream goes to the ordinary output, HDR10, rather than the display being sent a level 1
//! block that is not of those pictures), the window system sends what the decoder made, and the
//! demuxer does not make Dolby Vision of a stream whose HDR10+ never bring statistics. Asked by the
//! demuxer as it probes, by the decoder for each picture and by the window system for each picture
//! it presents: the measurement fails on the render thread at the first picture to be measured, so
//! the pictures decoded before that go out as the decoder made them.
constexpr bool Hdr10PlusFillFor(bool setting, bool measurementUnavailable)
{
  return setting && !measurementUnavailable;
}

/*!
 * \brief Hades: why the pictures of a Dolby Vision stream that is decoded for native output or for
 *        output as HDR10 do not come from VAAPI
 *
 * Both need them: what the bridge imports are the VAAPI surfaces of the base layer and of the
 * enhancement layer. The pictures of a stream that VAAPI does not decode are drawn by Kodi's
 * ordinary renderer, as Kodi plays them (and the enhancement layer is not decoded). (Hades: but for
 * single-layer Dolby Vision, CpuPicturesEligible(), which that renderer gives to the bridge from
 * the planes it uploads: no shortfall then.) Kodi's DRM
 * PRIME decoder does not come into it: the decoder factory gives such a stream to
 * CDVDVideoCodecFFmpeg, which uses VAAPI, whatever "Allow using DRM PRIME decoder" says.
 */
enum class DecoderShortfall
{
  NONE, //!< VAAPI decodes it
  VAAPI_OFF, //!< "Allow hardware acceleration - VAAPI" is off
  CODEC_OFF, //!< ... it is on, and the setting of VAAPI for the codec of the stream is off
  SOFTWARE, //!< both are on, or there is no VAAPI: VAAPI did not decode the stream
};

//! \param hardware the pictures come from VAAPI; \param vaapiThere VAAPI is there (its hardware
//! decoder is registered); \param vaapiOn, codecOn the settings
constexpr DecoderShortfall DecoderShortfallOf(bool hardware,
                                              bool vaapiThere,
                                              bool vaapiOn,
                                              bool codecOn)
{
  return hardware      ? DecoderShortfall::NONE
         : !vaapiThere ? DecoderShortfall::SOFTWARE
         : !vaapiOn    ? DecoderShortfall::VAAPI_OFF
         : !codecOn    ? DecoderShortfall::CODEC_OFF
                       : DecoderShortfall::SOFTWARE;
}

//! ... as the player information names it (hades.dv.reason); "" for NONE
constexpr const char* DecoderShortfallCode(DecoderShortfall shortfall)
{
  return shortfall == DecoderShortfall::VAAPI_OFF   ? "vaapioff"
         : shortfall == DecoderShortfall::CODEC_OFF ? "vaapicodec"
         : shortfall == DecoderShortfall::SOFTWARE  ? "software"
                                                    : "";
}

//! The decoder of a stream that is decoded for native output or for output as HDR10 gave its first
//! picture, from VAAPI or not (VideoPlayer, each time the stream opens): in the log when not, and
//! for the player information until the next video
//! (Hades: cpuPictures, the pictures that the processor decodes go to the bridge all the same:
//! VideoPicture::doviFromCpu)
void DecoderTook(bool hardware, bool cpuPictures, const CDVDStreamInfo& stream);
DecoderShortfall DecoderShortfallNow();
//! Hades: the decoder of the video that plays refused a picture for its base layer
//! (VideoPicture::doviBaseRefused, BaseLayerComposable()): for the player information until the
//! next video (NewVideo())
void BaseLayerRefused();
bool BaseLayerRefusedNow();
//! Hades: the pictures of the video that plays have come without their metadata (RPU) for so long that
//! it went to its ordinary output, or they are back (its decoder): for the player information; and
//! where its base layer is no picture by itself (approximate) the person is told, once a video, that
//! the colours are approximate
void MetadataMissing(bool missing, bool approximate);
bool MetadataMissingNow();

/*!
 * \brief Hades: whether Kodi's DRM PRIME decoder can decode a stream that no decoder of this build
 *        decodes to DRM PRIME in hardware
 *
 * It decodes such a stream in software into pictures of the formats that its renderer takes:
 * 8-bit ones only (IsSupportedSwFormat() of CDVDVideoCodecDRMPRIME). A stream of more bits finds no
 * format to take, and FFmpeg then refuses every packet with EPERM (measured with the HEVC Main 10
 * of a Dolby Vision stream, with the decoder's software path on the host). Open() leaves a stream
 * to the next decoder when its hints say more bits or a profile of more bits, whichever says it.
 * They can say 8 bits wrongly (a transport stream joined live, opened without stream info): what
 * the decoder then offers decides, and the stream is handed back (CDRMPRIMEHandBack).
 * \param bitDepth of the stream (CDVDStreamInfo::bitdepth, from the format the demuxer found; 0
 *        when not known, and 8 when it found none)
 * \param deepProfile its profile is one of more than 8 bits (HEVC Main 10, H.264 High 10, VP9
 *        profile 2 or 3)
 */
constexpr bool PrimeSoftwareTakes(int bitDepth, bool deepProfile)
{
  return bitDepth <= 8 && !deepProfile;
}

//! Whether any decoder of this build decodes to DRM PRIME in hardware (with the hardware
//! configurations that CDVDVideoCodecDRMPRIME looks for); asked once
bool PrimeHardwareDecoders();
} // namespace DVBRIDGE
