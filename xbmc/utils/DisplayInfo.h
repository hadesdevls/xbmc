/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/EdidHdmiPath.h"
#include "utils/EdidHdmiVic.h"

#include <memory>
#include <stdint.h>
#include <string>
#include <vector>

struct di_info;
struct di_cta_colorimetry_block;
struct di_cta_hdr_static_metadata_block;

namespace KODI
{
namespace UTILS
{

enum class Eotf
{
  TRADITIONAL_SDR,
  TRADITIONAL_HDR,
  PQ,
  HLG,
};

enum class Colorimetry
{
  // DRM order (DRM_MODE_COLORIMETRY_*)
  DEFAULT,
  SMPTE_170M_YCC,
  BT709_YCC,
  XVYCC_601,
  XVYCC_709,
  SYCC_601,
  OPYCC_601,
  OPRGB,
  BT2020_CYCC,
  BT2020_RGB,
  BT2020_YCC,
  DCI_P3_RGB_D65,
  DCI_P3_RGB_THEATER,
  RGB_WIDE_FIXED,
  RGB_WIDE_FLOAT,
  BT601_YCC,
  // CTA-861 only (not in DRM)
  ST2113_RGB,
  ICTCP,
};

//! The Dolby vendor-specific video data block (VSVDB) of an EDID, read from its raw bytes.
struct DolbyVideoBlock
{
  //! exactly one Dolby VSVDB in the EDID blocks that are read (identical copies of it count as
  //! one), of 5 bytes of payload or more
  bool valid = false;
  //! Hades: a Dolby VSVDB was seen, taken or not (in a block that is skipped, several different
  //! ones, one too short): what tells "a block that is not read" from "no block"
  bool seen = false;
  //! Hades: the extension blocks that are skipped, of which nothing is taken: a wrong checksum, a
  //! CTA block whose data blocks end out of it (byte 2), or a data block that runs past them. The
  //! kernel takes out blocks with a wrong checksum before user space sees the EDID (amdgpu, i915);
  //! NVIDIA's driver passes on those that it does not check (past the extension count of the base
  //! block). A skipped block used to make the whole EDID refused.
  unsigned int skippedBlocks = 0;
  //! Hades: copies of the Dolby VSVDB after the first, byte for byte the same, which count as one
  //! (an EDID read with a block twice, as when a read of its E-DDC segments gives the first again)
  unsigned int dolbyCopies = 0;
  //! Hades: a video capability data block with QS in the blocks that are read (all of them, past
  //! the extension count of the base block too), as the kernel reads it (drm_dvbridge.h)
  bool qs = false;
  unsigned int version = 0;
  unsigned int length = 0; //!< of the block's payload: 11 for the 12-byte form
  unsigned int dmVersion = 0; //!< display management version (version 1 and 2 blocks)
  bool standard = false; //!< Dolby Vision Standard with the Dolby vendor InfoFrame
  bool at2160p60 = false;

  //! Hades: Dolby Vision Low-Latency (source-led): the source maps the picture to the display
  //! described below and sends it as YCbCr 4:2:2 12-bit with the low-latency bit of the Dolby
  //! vendor InfoFrame (native output does so where the display has no Standard mode and the user
  //! turns it on). A version 2 block of 12 bytes or more always has it (its interface field adds
  //! the Standard mode and LL-HDMI to it); a 12-byte version 1 block has it with the low-latency
  //! field 1, the value that also means the Dolby vendor InfoFrame for the Standard mode.
  bool lowLatency = false;
  //! Version 2, interface 1 or 3: also LL-HDMI, low latency as RGB or YCbCr 4:4:4 at the depth of
  //! lowLatency444Bits (libdisplay-info names the two fields mode_low_latency_hdmi and yuv444)
  bool lowLatencyHdmi = false;
  unsigned int lowLatency444Bits = 0; //!< version 2: 0 (none, or the reserved value), 10 or 12
  bool yuv422At12Bits = false; //!< versions 1 and 2: the YUV 4:2:2 12-bit bit of the block
  bool globalDimming = false; //!< versions 1 and 2
  bool backlightControl = false; //!< version 2: the source may send backlight metadata
  unsigned int backlightMinNits = 0; //!< version 2: 25, 50, 75 or 100 cd/m2
  //! The display the source maps to: its black and its peak. Version 2 gives them as 12-bit PQ
  //! signal levels (targetMinPq, targetMaxPq); version 1 in cd/m2 (targetMinPq and targetMaxPq 0).
  unsigned int targetMinPq = 0;
  unsigned int targetMaxPq = 0;
  double targetMinNits = 0; //!< version 1 only; for version 2, PqLevelToNits(targetMinPq)
  double targetMaxNits = 0; //!< version 1 only; for version 2, PqLevelToNits(targetMaxPq)
  //! Its primaries, CIE 1931 xy of red, green and blue (version 2, and version 1 in its 12-byte
  //! form), all 0 when not read
  double redX = 0, redY = 0, greenX = 0, greenY = 0, blueX = 0, blueY = 0;

  //! Hades: the block asks for the older signalling, the HDMI 1.4b vendor InfoFrame (24 bytes, OUI
  //! 00-0C-03) with the tunnel of the Standard mode, in one of its three forms: version 0 of 26
  //! bytes, version 1 of 15 bytes, or version 1 of 12 bytes with the low-latency field 0 (TVs of
  //! 2016, LG OLED among them, and some later ones). Every block of the EDID valid, as above, and
  //! the block the only Dolby VSVDB. The fields above keep what they say without it.
  bool hdmi14bAsked = false;
  //! ... and the EDID lets the source select the RGB quantization range (a video capability data
  //! block with QS anywhere in it), which the full range RGB of the tunnel's AVI InfoFrame needs:
  //! a display that native output can send that signalling to
  bool hdmi14b = false;
  bool hdmi14bAt2160p60 = false; //!< ... the 2160p60 bit of that block
  //! ... the version of Dolby Vision display management of that block: of version 1, its field + 2
  //! (as dmVersion); of version 0, its major version (2: the blocks known say 2.8 and 2.12)
  unsigned int hdmi14bDmVersion = 0;

  //! Hades: the block is not understood, and the display is sent the Standard mode because its user
  //! saw it there (CDisplayInfo::TakeDolbyVisionAsTried())
  bool tried = false;

  //! The block can be read but none of the interfaces it describes is understood.
  //! HDMI 1.4b is recognizable even if the link cannot carry it.
  bool ModeUnknown() const
  {
    return valid && (tried || (!standard && !lowLatency && !hdmi14bAsked));
  }
};

//! Hades: what a display declares in its HDMI Forum block (the HF-VSDB of HDMI 2.1, or the HF-SCDB
//! of HDMI 2.1a), as libdisplay-info reads it (di_cta_hdmi_scds): for the player information (what
//! the TV declares). Of an EDID with both, the most that either says.
struct HdmiForumSink
{
  bool declared = false; //!< the EDID has one
  //! Max_FRL_Rate: 0 (no FRL: TMDS only) to 6 (4 lanes at 12 Gb/s), the numbers of the FRL rate of
  //! NV_OUTPUT_LINK too (HOTPLUG_RELINK::FrlLanesAndGbps())
  unsigned int maxFrlRate = 0;
  unsigned int maxTmdsMhz = 0; //!< Max_TMDS_Character_Rate; 0 where it is 340 MHz or less
  bool allm = false; //!< Auto Low-Latency Mode
  bool qms = false; //!< Quick Media Switching (QMS-VRR, HDMI 2.1a)
  unsigned int vrrMinHz = 0; //!< VRRmin; 0: no HDMI VRR
  unsigned int vrrMaxHz = 0; //!< VRRmax; 0 where the block gives none
};

//! Hades: cd/m2 of a 12-bit PQ signal level (SMPTE ST 2084 EOTF of level / 4095), as the Dolby
//! VSVDB gives the black and the peak of its target display
double PqLevelToNits(unsigned int level);

class CDisplayInfo
{
public:
  //! \param log whether what was read is written to the log
  static std::unique_ptr<CDisplayInfo> Create(const std::vector<uint8_t>& edid, bool log = true);

  ~CDisplayInfo();

  bool SupportsHDRStaticMetadataType1() const;
  //! Hades: the desired content max luminance of its HDR static metadata block, cd/m2 (CTA-861.3);
  //! 0 where it gives none
  float DesiredContentMaxLuminance() const;

  bool SupportsEOTF(Eotf eotf) const;

  bool SupportsDolbyVision() const { return m_dolbyVision; }
  //! Hades: HDR10+, by its vendor-specific video data block (IEEE OUI 90-84-8B) of application
  //! version 1 or later, what the sources that send its InfoFrame require. This is what add-ons
  //! are told (System.SupportedHDRTypes) and what the choice of HDR10+ sent as Dolby Vision reads:
  //! a display of version 0 is not told as one, because almost all HDR10+ metadata are of version
  //! 1, which it is not sent (CHDR10PlusOutput::VersionFits()). Whether it should be is the user's
  //! decision. What may go out to the display: DeclaresHDR10Plus() and HDR10PlusVersion().
  bool SupportsHDR10Plus() const { return m_hdr10PlusVersion >= 1; }
  //! ... a block of any application version, 0 too: libdisplay-info 0.4.0 does not keep a block of
  //! version 0 (it expects 1), so the version is read from the raw EDID (Hdr10PlusBlockVersion())
  bool DeclaresHDR10Plus() const { return m_hdr10PlusVersion >= 0; }
  //! ... the application version of that block, the highest of several, -1 without one
  int HDR10PlusVersion() const { return m_hdr10PlusVersion; }
  //! Hades: the display declares HDMI VRR: a VRRmin in its HDMI Forum block (HF-VSDB or HF-SCDB),
  //! the field NVKMS logs for HDMI VRR (nvDpyUpdateHdmiVRRCaps())
  bool SupportsHdmiVrr() const { return m_hdmiVrr; }
  //! Hades: the VRR range of that HDMI Forum block, in Hz (0 and 0 where it declares none), whether
  //! it declares QMS, and the range of AMD's FreeSync block (vendor data block, OUI 00-00-1A: amdgpu
  //! takes the VRR of an HDMI display from it alone; 0 and 0 without one). An LG TV changes them with
  //! its VRR, FreeSync and QMS settings. For "Video at its own rate with VRR"
  //! (windowing/gbm/VrrVideo.h)
  int HdmiVrrMin() const { return m_hdmiVrrMin; }
  int HdmiVrrMax() const { return m_hdmiVrrMax; }
  bool DeclaresQms() const { return m_qms; }
  int FreeSyncMin() const { return m_freeSyncMin; }
  int FreeSyncMax() const { return m_freeSyncMax; }
  //! Hades: what the display declares in its HDMI Forum block, for the player information
  const HdmiForumSink& GetHdmiForumSink() const { return m_hdmiForum; }
  //! Hades: the display declares FreeSync over HDMI: AMD's vendor-specific data block is in the
  //! EDID (ReadFreeSync()), for the player information
  bool DeclaresFreeSync() const { return m_freeSync; }
  //! Hades: what decides whether NVIDIA's driver names a 4K mode by an HDMI VIC and puts its CTA VIC in the
  //! AVI InfoFrame with HDR10+ (KODI::UTILS::NvkmsAviCtaVicWithHdr10Plus()), read from the raw EDID
  const HdmiVicSink& GetHdmiVicSink() const { return m_hdmiVicSink; }
  //! Hades: whether this EDID comes from the display or from a device between (its HDMI address), and the sound
  //! formats it declares, read from the raw EDID (EdidHdmiPath.h), for the player information and the log
  const EdidHdmiPath& GetHdmiPath() const { return m_hdmiPath; }
  //! Dolby Vision Standard (TV-led) with the Dolby vendor InfoFrame, by the rule of the kernel
  //! backends (amdgpu, and i915/xe since linux-9938: the same one): exactly one Dolby VSVDB in
  //! valid EDID blocks, of version 2 with the Standard interface, or of version 1 in its 12-byte
  //! form with the low-latency field 1, of any display management version (Hades: what a display of
  //! 2 or 3 is sent, see StandardDolbyVisionDmVersion()).
  bool SupportsStandardDolbyVision() const { return m_dolbyVideo.standard; }
  //! The version of the block that advertises Dolby Vision Standard: 1 or 2, 0 without it.
  unsigned int StandardDolbyVisionVersion() const
  {
    return m_dolbyVideo.standard ? m_dolbyVideo.version : 0;
  }
  //! Hades: the version of Dolby Vision display management that the block which advertises Dolby
  //! Vision Standard gives (2 and up), 0 without it: which content mapping the display reads.
  unsigned int StandardDolbyVisionDmVersion() const
  {
    return m_dolbyVideo.standard ? m_dolbyVideo.dmVersion : 0;
  }
  //! Hades: the only Dolby VSVDB is of a version that came after those known here (0 to 2): it says
  //! nothing that can be read, and the display may take the Standard mode all the same. The rule of
  //! the kernel's DVBRIDGE_DV_UNREAD_LAB (drm_dvbridge.h, linux-9869).
  bool DolbyVisionUnknownVersion() const { return m_dolbyVideo.valid && m_dolbyVideo.version > 2; }
  //! Hades: ... from here on such a display takes the Standard mode, up to 2160p at 30 Hz, with a
  //! display management of a version not known: on a copy of its own, for the display whose user
  //! tries it or saw it (videoscreen.hadesdvtrydisplay, CWinSystemGbm::DVDisplayInfo())
  void TakeDolbyVisionAsTried()
  {
    if (DolbyVisionUnknownVersion())
      m_dolbyVideo.standard = m_dolbyVideo.tried = true;
  }
  bool DolbyVisionTried() const { return m_dolbyVideo.tried; }
  //! The EDID has a Dolby Vision block that the rule above does not read: in an EDID block that is
  //! skipped (not valid), several different Dolby Vision blocks, or one too short.
  bool DolbyVisionBlockInvalid() const { return m_dolbyVision && !m_dolbyVideo.valid; }
  //! Hades: the first extension block that is byte for byte block 0 (0: none). A display's EDID is
  //! read in segments of two blocks (E-DDC); a read that ignores the segment gives blocks 0 and 1
  //! again for 2 and 3, and the blocks of the display that are there are not read. Kodi probes the
  //! output once more when a video starts (CWinSystemGbm::CheckDisplayChange()).
  unsigned int BaseBlockCopy() const { return m_baseBlockCopy; }
  //! Hades: the blocks that the EDID counts and that are not in it (EdidMissingBlocks()): it was
  //! cut where it was read, and what a block that is missing holds (a Dolby Vision block among
  //! them) is not known; 0 for an EDID that is whole
  unsigned int EdidMissingBlocks() const { return m_edidMissingBlocks; }
  //! Hades: the shape of the EDID, for the log where Dolby Vision is not taken from it: its size,
  //! its blocks and how each was read, the HDMI Forum EEODB, where the Dolby OUI is in its bytes
  //! and the Dolby VSVDBs (EdidShapeOf())
  const std::string& EdidShape() const { return m_edidShape; }
  //! Hades: the EDID as it was read (for what is read of it elsewhere: the speakers that it
  //! declares, SpeakerPlan.h)
  const std::vector<uint8_t>& Edid() const { return m_edid; }
  //! Dolby Vision Standard at 2160p above 30 Hz: always with a version 2 block, with a version 1
  //! block only when it advertises 2160p60.
  bool SupportsStandardDolbyVision2160p60() const
  {
    return m_dolbyVideo.standard && m_dolbyVideo.at2160p60;
  }
  //! Dolby Vision only with the older signalling, the HDMI 1.4b vendor InfoFrame (24 bytes, OUI
  //! 00-0C-03), which native output does not send: a version 0 block, the 15-byte version 1 block, or
  //! the 12-byte one with the low-latency field 0.
  bool SupportsLegacyDolbyVisionOnly() const
  {
    return m_dolbyVideo.valid && !m_dolbyVideo.standard && m_dolbyVideo.version < 2;
  }
  //! Hades: Dolby Vision with that older signalling, over the tunnel of the Standard mode: the
  //! block asks for it (DolbyVideoBlock::hdmi14bAsked) and the display lets the source select the
  //! RGB range (DolbyVideoBlock::hdmi14b), the rule that the kernel backends follow for it. Native
  //! output sends it only where the user turns it on (videoscreen.hadesdvhdmi14b): whether a
  //! display takes it cannot be known from here.
  bool SupportsHdmi14bDolbyVision() const { return m_dolbyVideo.hdmi14b; }
  //! ... at 2160p above 30 Hz: with the 2160p60 bit of the block
  bool SupportsHdmi14bDolbyVision2160p60() const
  {
    return m_dolbyVideo.hdmi14b && m_dolbyVideo.hdmi14bAt2160p60;
  }
  //! ... the version of Dolby Vision display management that its block gives (2 and up), 0 without
  //! it: which content mapping the display reads
  unsigned int Hdmi14bDolbyVisionDmVersion() const
  {
    return m_dolbyVideo.hdmi14b ? m_dolbyVideo.hdmi14bDmVersion : 0;
  }
  //! Hades: the display takes Dolby Vision Low-Latency (DolbyVideoBlock::lowLatency), with or
  //! without the Standard mode: by the rule of the kernel backends for it (drm_dvbridge_ll_edid(),
  //! which a host test compares with this one)
  bool SupportsLowLatencyDolbyVision() const
  {
    return m_dolbyVideo.valid && m_dolbyVideo.lowLatency;
  }
  //! ... at 2160p above 30 Hz: always with a version 2 block, with the 12-byte version 1 block only
  //! when it advertises 2160p60
  bool SupportsLowLatencyDolbyVision2160p60() const
  {
    return SupportsLowLatencyDolbyVision() && m_dolbyVideo.at2160p60;
  }
  //! Dolby Vision Low-Latency only: a version 2 block of 12 bytes or more without the Standard
  //! interface. A TV input in its game mode advertises it (LG with Quick Frame Transport), and so
  //! does a display that has only the low-latency (player-led) form, whatever its settings.
  bool SupportsLowLatencyDolbyVisionOnly() const
  {
    return m_dolbyVideo.valid && !m_dolbyVideo.standard && m_dolbyVideo.version == 2 &&
           m_dolbyVideo.length >= 11;
  }
  //! Hades: the Dolby VSVDB as it was read (valid false without exactly one in valid EDID blocks)
  const DolbyVideoBlock& GetDolbyVideoBlock() const { return m_dolbyVideo; }
  //! An HDR TV input in its HDMI 1.4 compatibility mode (LG "HDMI Deep Colour" off, and the like
  //! of other makers): the EDID offers 2160p at 50 and 60 Hz only as YCbCr 4:2:0 and has no HDMI
  //! Forum block, although an HDR TV has inputs for the full HDMI 2.0 rate.
  bool UhdLimitedToHdmi14() const
  {
    return m_uhd420Only && (m_hdr_static_metadata != nullptr || m_dolbyVision);
  }
  //! The sink lets the source select the RGB quantization range (VCDB QS bit)
  bool SupportsRGBQuantizationSelection() const { return m_rgbQuantizationSelectable; }
  //! Hades: the EDID declares YCbCr 4:2:2 in a CTA-861 block, as the kernel reads it: what HDR over
  //! the tunnel as YCbCr 4:2:2 asks of the display (EdidYcbcr422.h)
  bool SupportsYCbCr422() const { return m_ycbcr422; }

  bool SupportsColorimetry(Colorimetry colorimetry) const;

  //! Hades: the maker and the model that the EDID gives ("unknown" when it gives none)
  const std::string& GetMake() const { return m_make; }
  const std::string& GetModel() const { return m_model; }

private:
  explicit CDisplayInfo(const std::vector<uint8_t>& edid);

  bool IsValid() const;
  void Parse();
  void LogInfo() const;

  struct DiInfoDeleter
  {
    void operator()(di_info* p);
  };

  std::unique_ptr<di_info, DiInfoDeleter> m_info;

  std::string m_make;
  std::string m_model;

  const di_cta_colorimetry_block* m_colorimetry = nullptr;
  const di_cta_hdr_static_metadata_block* m_hdr_static_metadata = nullptr;
  bool m_dolbyVision = false;
  int m_hdr10PlusVersion{-1}; //!< Hades: see HDR10PlusVersion()
  bool m_hdmiVrr = false; //!< Hades: see SupportsHdmiVrr()
  int m_hdmiVrrMin = 0; //!< Hades: see HdmiVrrMin()
  int m_hdmiVrrMax = 0;
  bool m_qms = false;
  int m_freeSyncMin = 0;
  int m_freeSyncMax = 0;
  HdmiForumSink m_hdmiForum; //!< Hades: see GetHdmiForumSink()
  bool m_freeSync = false; //!< Hades: see DeclaresFreeSync()
  bool m_ycbcr422 = false; //!< Hades: see SupportsYCbCr422()
  HdmiVicSink m_hdmiVicSink; //!< Hades: see GetHdmiVicSink()
  EdidHdmiPath m_hdmiPath; //!< Hades: see GetHdmiPath()
  DolbyVideoBlock m_dolbyVideo; //!< read from the raw EDID, see the constructor
  bool m_uhd420Only = false; //!< read from the raw EDID, see UhdLimitedToHdmi14()
  bool m_rgbQuantizationSelectable = false;
  unsigned int m_baseBlockCopy = 0; //!< Hades: see BaseBlockCopy()
  unsigned int m_edidMissingBlocks = 0; //!< Hades: see EdidMissingBlocks()
  std::string m_edidShape; //!< Hades: see EdidShape()
  std::vector<uint8_t> m_edid; //!< Hades: see Edid()
};

//! Hades: the shape of an EDID (CDisplayInfo::EdidShape()), one line: its bytes and blocks, the
//! extension count of the base block, the HDMI Forum EEODB, the blocks that it counts and that are
//! not there, the tag and the validity of each block (up to 16 of them), every place of the Dolby
//! OUI (46 d0 00) in its bytes (up to 8), the bytes of each Dolby VSVDB (up to 4) with what its
//! version and interface say, and the OUI of each other vendor-specific video data block (up to 4)
std::string EdidShapeOf(const std::vector<uint8_t>& edid);
//! Hades: the blocks that an EDID counts and that are not in it: its HDMI Forum EEODB where it has
//! one, as DRM reads it (drm_edid.c: the first data block of block 1, a CTA block of revision 3 or
//! later), else the extension count of its base block, against the whole blocks that were read. A
//! driver that cuts the EDID at the extension count of the base block leaves out the blocks that
//! only the EEODB counts. 0 for an EDID that is whole, or that is not one.
unsigned int EdidMissingBlocks(const std::vector<uint8_t>& edid);
//! Hades: the first extension block of the EDID that is byte for byte its block 0; 0 for none
unsigned int EdidBaseBlockCopy(const std::vector<uint8_t>& edid);

} // namespace UTILS
} // namespace KODI
