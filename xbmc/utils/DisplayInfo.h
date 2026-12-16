/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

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
  bool valid = false; //!< valid EDID blocks with exactly one Dolby VSVDB
  unsigned int version = 0;
  unsigned int length = 0; //!< of the block's payload: 11 for the 12-byte form
  unsigned int dmVersion = 0; //!< display management version (version 1 and 2 blocks)
  bool standard = false; //!< Dolby Vision Standard with the Dolby vendor InfoFrame
  bool at2160p60 = false;
  bool eeodb = false; //!< the EDID is longer than its extension count (HDMI Forum EEODB)
};

class CDisplayInfo
{
public:
  //! \param log whether what was read is written to the log
  static std::unique_ptr<CDisplayInfo> Create(const std::vector<uint8_t>& edid, bool log = true);

  ~CDisplayInfo();

  bool SupportsHDRStaticMetadataType1() const;

  bool SupportsEOTF(Eotf eotf) const;

  bool SupportsDolbyVision() const { return m_dolbyVision; }
  //! Dolby Vision Standard (TV-led) with the Dolby vendor InfoFrame, by the rule of the amdgpu
  //! kernel backend: exactly one Dolby VSVDB in valid EDID blocks, of version 2 with the Standard
  //! interface, or of version 1 in its 12-byte form with the low-latency field 1 and display
  //! management version 4 or later (the metadata sent is the one of that version).
  bool SupportsStandardDolbyVision() const { return m_dolbyVideo.standard; }
  //! The version of the block that advertises Dolby Vision Standard: 1 or 2, 0 without it.
  unsigned int StandardDolbyVisionVersion() const
  {
    return m_dolbyVideo.standard ? m_dolbyVideo.version : 0;
  }
  //! Dolby Vision Standard from a 12-byte block (the only form the i915/xe backend takes).
  bool StandardDolbyVisionBlockIs12Bytes() const
  {
    return m_dolbyVideo.standard && m_dolbyVideo.length == 11;
  }
  //! The EDID is longer than its base block's extension count (an HDMI Forum EEODB), which the
  //! i915/xe backend does not take.
  bool EdidExtendedByEEODB() const { return m_dolbyVideo.eeodb; }
  //! The EDID has a Dolby Vision block that the rule above does not read: in an EDID block that is
  //! not valid, or with several Dolby Vision blocks.
  bool DolbyVisionBlockInvalid() const { return m_dolbyVision && !m_dolbyVideo.valid; }
  //! Dolby Vision Standard at 2160p above 30 Hz: always with a version 2 block, with a version 1
  //! block only when it advertises 2160p60.
  bool SupportsStandardDolbyVision2160p60() const
  {
    return m_dolbyVideo.standard && m_dolbyVideo.at2160p60;
  }
  //! Dolby Vision only in an older version, which native output does not implement: a version 0
  //! block, or a version 1 block for the HDMI 1.4b vendor InfoFrame or with display management
  //! before version 4.
  bool SupportsLegacyDolbyVisionOnly() const
  {
    return m_dolbyVideo.valid && !m_dolbyVideo.standard && m_dolbyVideo.version < 2;
  }
  //! Dolby Vision Low-Latency only: a version 2 block of 12 bytes or more without the Standard
  //! interface, what a TV input in its game mode advertises.
  bool SupportsLowLatencyDolbyVisionOnly() const
  {
    return m_dolbyVideo.valid && !m_dolbyVideo.standard && m_dolbyVideo.version == 2 &&
           m_dolbyVideo.length >= 11;
  }
  //! An HDR TV input in its HDMI 1.4 compatibility mode (LG "HDMI Deep Colour" off, and the like
  //! of other makers): the EDID offers 2160p at 50 and 60 Hz only as YCbCr 4:2:0 and has no HDMI
  //! Forum block, although an HDR TV has inputs for the full HDMI 2.0 rate.
  bool UhdLimitedToHdmi14() const
  {
    return m_uhd420Only && (m_hdr_static_metadata != nullptr || m_dolbyVision);
  }
  //! The sink lets the source select the RGB quantization range (VCDB QS bit)
  bool SupportsRGBQuantizationSelection() const { return m_rgbQuantizationSelectable; }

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
  DolbyVideoBlock m_dolbyVideo; //!< read from the raw EDID, see the constructor
  bool m_uhd420Only = false; //!< read from the raw EDID, see UhdLimitedToHdmi14()
  bool m_rgbQuantizationSelectable = false;
};

} // namespace UTILS
} // namespace KODI
