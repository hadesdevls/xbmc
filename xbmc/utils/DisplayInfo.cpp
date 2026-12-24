/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DisplayInfo.h"

#include "utils/EdidFreeSync.h"
#include "utils/EdidHdr10Plus.h"
#include "utils/EdidYcbcr422.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <iterator>

extern "C"
{
#include <libdisplay-info/cta.h>
#include <libdisplay-info/edid.h>

  namespace
  {
  /*!
 * \brief Hades: the range of AMD's FreeSync block in the CTA extensions of an EDID: a vendor-specific
 *        data block with OUI 00-00-1A whose feature byte says FreeSync, its minimum and maximum
 *        refresh rate in Hz in the bytes after it, as amdgpu reads it for an HDMI display
 *        (parse_hdmi_amd_vsdb()); 0 and 0 without one
 */
  void FreeSyncRange(const std::vector<uint8_t>& edid, int& min, int& max)
  {
    min = max = 0;
    for (size_t ext = 128; ext + 128 <= edid.size(); ext += 128)
    {
      const uint8_t* b = edid.data() + ext;
      if (b[0] != 0x02)
        continue;
      const size_t end = std::min<size_t>(b[2], 127);
      for (size_t i = 4; i < end;)
      {
        const unsigned int tag = b[i] >> 5;
        const size_t length = b[i] & 0x1f;
        if (i + 1 + length > end)
          break;
        // tag 3, OUI 00-00-1A (little-endian), then version, features, minimum, maximum
        if (tag == 3 && length >= 7 && b[i + 1] == 0x1a && b[i + 2] == 0x00 && b[i + 3] == 0x00 &&
            (b[i + 5] & 0x01) && b[i + 6] > 0 && b[i + 7] > b[i + 6])
        {
          min = b[i + 6];
          max = b[i + 7];
          return;
        }
        i += 1 + length;
      }
    }
  }
  } // namespace
#include <libdisplay-info/info.h>
}

using namespace KODI;
using namespace UTILS;

namespace
{
// The Dolby VSVDB, read from the raw EDID with the rule of the kernel backends (amdgpu's
// amdgpu_dm_dvbridge_edid_standard() and, since linux-9938, i915's intel_dv_lab_edid(), which a
// host test compares with this function) so that Kodi and the kernel take the same displays: every
// block (an HDMI Forum EEODB may make the EDID longer than its extension count) and exactly one
// Dolby VSVDB. libdisplay-info gives neither the length of a version 1 block nor its whole
// low-latency field, and stops at the extension count.
// - Hades: an extension block that is not valid (a wrong checksum, a CTA block whose data blocks
//   end out of it, a data block that runs past them) is skipped, and nothing of it is taken: not
//   its Dolby VSVDB, not its QS. It used to make the whole EDID refused, which DRM does not do (it
//   takes out the blocks with a wrong checksum, edid_filter_invalid_blocks()); NVIDIA's driver
//   passes on the blocks past the extension count of the base block without checking them. A base
//   block that is not valid still refuses the EDID: its extension count is not known.
// - Hades: copies of the Dolby VSVDB, byte for byte the same, count as one (an EDID read with
//   blocks twice); two different Dolby VSVDBs are still refused.
// - Version 2 with interface 2 or 3 advertises the Standard mode; 2160p60 is always there.
// - A 12-byte version 1 block with the low-latency field 1 advertises the Standard mode with the
//   same Dolby vendor InfoFrame (0 there, the 15-byte form and version 0 mean the HDMI 1.4b
//   vendor InfoFrame), of any display management version (Hades: a display of 2 or 3 is sent the
//   content mapping v2.9 part of the metadata, which it reads: dvbridge_set_display_management()).
// - Hades: the HDMI 1.4b vendor InfoFrame with the tunnel of the Standard mode is what the HDMI
//   transmitter of Amlogic sends for the other forms (hdmitx_set_vsif_pkt(): "ver0 and ver1_15 and
//   ver1_12bit with ll= 0 use hdmi 1.4b VSIF"), which its EDID reader takes as version 0 with a
//   payload of 0x19 bytes and version 1 with 0x0E, or 0x0B with the low-latency field 0
//   (hdmi14bAsked). With QS in a video capability data block anywhere in the EDID, as the Standard
//   tunnel needs it (hdmi14b). Read at the end of the walk, which goes over every block and checks
//   each as above; nothing else of the result depends on it.
DolbyVideoBlock ScanDolbyVideo(const std::vector<uint8_t>& edid)
{
  static constexpr uint8_t magic[8] = {0, 255, 255, 255, 255, 255, 255, 0};
  const size_t size = edid.size();
  if (size < 128 || size % 128 || size < (edid[126] + 1u) * 128 ||
      !std::equal(std::begin(magic), std::end(magic), edid.begin()))
    return {};
  DolbyVideoBlock result;
  // (what is known of the EDID once it is refused: that it has a Dolby VSVDB)
  DolbyVideoBlock refused;
  // Hades: for the HDMI 1.4b verdict (at the end): the payload of the Dolby VSVDB, and whether a
  // video capability data block says QS
  const uint8_t* dolby = nullptr;
  bool qs = false;
  for (size_t block = 0; block < size / 128; ++block)
  {
    const uint8_t* b = edid.data() + block * 128;
    unsigned int sum = 0;
    for (size_t i = 0; i < 128; ++i)
      sum += b[i];
    // Hades: (an extension block that is not valid is skipped: see above)
    const auto skip = [&]
    {
      result.skippedBlocks++;
      refused.skippedBlocks++;
      // (a Dolby VSVDB in it is seen, not taken: as far as its data blocks can be followed)
      if (b[0] == 0x02 && b[1] >= 3 && b[2] >= 4 && b[2] <= 127)
        for (unsigned int pos = 4; pos < b[2] && pos + (b[pos] & 31u) + 1 <= b[2];
             pos += (b[pos] & 31u) + 1)
          if ((b[pos] >> 5) == 7 && (b[pos] & 31u) >= 4 && b[pos + 1] == 1 &&
              b[pos + 2] == 0x46 && b[pos + 3] == 0xd0 && b[pos + 4] == 0)
            result.seen = refused.seen = true;
    };
    if (sum % 256)
    {
      if (block == 0)
        return {};
      skip();
      continue;
    }
    if (block == 0 || b[0] != 0x02 || b[1] < 3)
      continue;
    const unsigned int end = b[2];
    if (end == 0)
      continue;
    if (end < 4 || end > 127)
    {
      skip();
      continue;
    }
    // Hades: every data block inside the CTA block, before anything of it is taken
    unsigned int at = 4;
    while (at < end && at + (b[at] & 31u) + 1 <= end)
      at += (b[at] & 31u) + 1;
    if (at < end)
    {
      skip();
      continue;
    }
    for (unsigned int pos = 4; pos < end;)
    {
      const unsigned int len = b[pos] & 31;
      const uint8_t* data = b + pos + 1;
      // Hades: video capability data block (extended tag 0) with QS, of a payload of two bytes as
      // the kernel reads it
      if ((b[pos] >> 5) == 7 && len == 2 && data[0] == 0 && (data[1] & 0x40))
        qs = true;
      // Extended vendor-specific video data block, little-endian Dolby OUI
      if ((b[pos] >> 5) == 7 && len >= 4 && data[0] == 1 && data[1] == 0x46 && data[2] == 0xd0 &&
          data[3] == 0)
      {
        result.seen = refused.seen = true;
        // Hades: a copy of the one found, byte for byte (its length too), counts as that one
        if (dolby && b[pos] == dolby[-1] && std::equal(data, data + len, dolby))
        {
          result.dolbyCopies++;
          pos += len + 1;
          continue;
        }
        if (dolby || len < 5)
          return refused;
        dolby = data;
        result.valid = true;
        result.length = len;
        result.version = data[4] >> 5;
        if (result.version == 1 || result.version == 2)
          result.dmVersion = ((data[4] >> 2) & 7) + 2;
        // The payload after the OUI (data[4] on) as libdisplay-info 0.4.0 reads it (cta.c, the
        // Dolby video block), which it calls data[0] to data[6]
        const uint8_t* p = data + 4;
        if (result.version == 2 && len >= 11)
        {
          result.standard = (data[6] & 3) >= 2;
          result.at2160p60 = true;
          // Low latency is the mode of every version 2 block; the interface field (p[2], bits 1
          // and 0) adds LL-HDMI with 1 or 3 and the Standard mode with 2 or 3.
          result.lowLatency = true;
          result.lowLatencyHdmi = (p[2] & 1) != 0;
          const unsigned int yuv444 = ((p[3] & 1u) << 1) | (p[4] & 1u);
          result.lowLatency444Bits = yuv444 == 1 ? 10 : yuv444 == 2 ? 12 : 0;
          result.yuv422At12Bits = (p[0] & 1) != 0;
          result.backlightControl = (p[0] & 2) != 0;
          result.globalDimming = (p[1] & 4) != 0;
          result.backlightMinNits = 25 + (p[1] & 3u) * 25;
          result.targetMinPq = 20 * (p[1] >> 3u);
          result.targetMaxPq = 2055 + 65 * (p[2] >> 3u);
          result.redX = 0.625 + (p[5] >> 3) / 256.0;
          result.redY = 0.25 + (p[6] >> 3) / 256.0;
          result.greenX = (p[3] >> 1) / 256.0;
          result.greenY = 0.5 + (p[4] >> 1) / 256.0;
          result.blueX = 0.125 + (p[5] & 7) / 256.0;
          result.blueY = 0.03125 + (p[6] & 7) / 256.0;
        }
        else if (result.version == 1 && len == 11)
        {
          result.standard = (data[7] & 3) == 1;
          result.at2160p60 = (data[4] & 2) != 0;
          // The low-latency field (p[3], bits 1 and 0) at 1: low latency next to the Standard mode
          // (libdisplay-info reads bit 0 alone; with 3, neither this rule nor the Standard one
          // above takes the block)
          result.lowLatency = (data[7] & 3) == 1;
          result.yuv422At12Bits = (p[0] & 1) != 0;
          result.globalDimming = (p[1] & 1) != 0;
          result.targetMaxNits = (p[1] >> 1) * 50.0 + 100;
          const double lm = (p[2] >> 1) / 127.0;
          result.targetMinNits = lm * lm;
          // The primaries of the 12-byte form, in steps of 1/256 from their minimum
          result.redX = 0.625 + (p[6] >> 3) / 256.0;
          result.redY = 0.25 + (((p[6] & 7u) << 2) | ((p[5] & 1u) << 1) | (p[4] & 1u)) / 256.0;
          result.greenX = (p[4] >> 1) / 256.0;
          result.greenY = 0.5 + (p[5] >> 1) / 256.0;
          result.blueX = 0.125 + (p[3] >> 5) / 256.0;
          result.blueY = 0.03125 + ((p[3] >> 2) & 7u) / 256.0;
        }
      }
      pos += len + 1;
    }
  }
  result.qs = qs;
  // Hades: the HDMI 1.4b vendor InfoFrame (above), once the whole EDID has been read with this
  // block its only Dolby VSVDB
  if (dolby)
  {
    const unsigned int len = result.length;
    if ((result.version == 0 && len == 25) || (result.version == 1 && len == 14) ||
        (result.version == 1 && len == 11 && (dolby[7] & 3) == 0))
    {
      result.hdmi14bAsked = true;
      result.hdmi14b = qs;
      result.hdmi14bAt2160p60 = (dolby[4] & 2) != 0;
      // Version 1: the field of dmVersion. Version 0: the byte of its major and minor version,
      // after the flags (dolby[4]), the 12 of the primaries and the white point and the 3 of the
      // target's levels (Amlogic's hdmi_tx_edid.c), whose major version the metadata go by
      result.hdmi14bDmVersion = result.version == 1 ? ((dolby[4] >> 2) & 7) + 2 : dolby[20] >> 4;
    }
  }
  return result;
}

// 2160p at 50 or 60 Hz offered only as YCbCr 4:2:0 (a YCbCr 4:2:0 Video Data Block with one of
// those modes) by an EDID without an HDMI Forum block: what fits in the HDMI 1.4 rate. Read from
// the raw EDID, as the Dolby block above.
bool ScanUhd420Only(const std::vector<uint8_t>& edid)
{
  static constexpr uint8_t magic[8] = {0, 255, 255, 255, 255, 255, 255, 0};
  const size_t size = edid.size();
  if (size < 128 || size % 128 || !std::equal(std::begin(magic), std::end(magic), edid.begin()))
    return false;
  bool uhd420 = false;
  bool hdmiForum = false;
  for (size_t block = 1; block < size / 128; ++block)
  {
    const uint8_t* b = edid.data() + block * 128;
    if (b[0] != 0x02 || b[1] < 3)
      continue;
    const unsigned int end = b[2];
    if (end < 4 || end > 127)
      continue;
    for (unsigned int pos = 4; pos < end;)
    {
      const unsigned int tag = b[pos] >> 5;
      const unsigned int len = b[pos] & 31;
      const uint8_t* data = b + pos + 1;
      if (pos + len + 1 > end)
        return false;
      // HDMI Forum vendor-specific data block (OUI C4-5D-D8) or sink capability data block
      if ((tag == 3 && len >= 3 && data[0] == 0xd8 && data[1] == 0x5d && data[2] == 0xc4) ||
          (tag == 7 && len >= 1 && data[0] == 0x79))
        hdmiForum = true;
      // YCbCr 4:2:0 Video Data Block: 2160p50/60 at 16:9, 256:135 and 64:27
      if (tag == 7 && len >= 2 && data[0] == 0x0e)
      {
        for (unsigned int i = 1; i < len; ++i)
        {
          const unsigned int vic = data[i];
          uhd420 |= vic == 96 || vic == 97 || vic == 101 || vic == 102 || vic == 106 || vic == 107;
        }
      }
      pos += len + 1;
    }
  }
  return uhd420 && !hdmiForum;
}

// Hades: the count of the HDMI Forum EEODB of an EDID (HDMI 2.1, 10.3.6), -1 without one: where
// DRM reads it (drm_edid.c, edid_hfeeodb_extension_block_count()), the first data block of block 1,
// a CTA-861 block of revision 3 or later whose data blocks take 3 bytes or more, of the extended tag
// 0x78 with a payload of 2 bytes or more, with a base block that counts an extension
int HfEeodbCount(const std::vector<uint8_t>& edid)
{
  if (edid.size() < 256 || edid[126] == 0 || edid[128] != 0x02 || edid[129] < 3 ||
      edid[130] < 4 + 3 || edid[130] > 127 || (edid[132] >> 5) != 7 || (edid[132] & 31) < 2 ||
      edid[133] != 0x78)
    return -1;
  return edid[134];
}

// Hades: what the version and the interface of a Dolby VSVDB say (b: its header byte), for the
// shape of the EDID, by the rule of ScanDolbyVideo()
std::string DolbyBlockKind(const uint8_t* b)
{
  const unsigned int len = b[0] & 31;
  const uint8_t* data = b + 1;
  if (len < 5)
    return "too short";
  const unsigned int version = data[4] >> 5;
  if (version == 2)
  {
    if (len < 11)
      return "version 2, too short";
    static constexpr const char* interfaces[4] = {
        "Low-Latency only", "Low-Latency and LL-HDMI only", "Standard and Low-Latency",
        "Standard, Low-Latency and LL-HDMI"};
    return StringUtils::Format("version 2, {}", interfaces[data[6] & 3]);
  }
  if (version == 1 && len == 11)
    return (data[7] & 3) == 1   ? "version 1 of 12 bytes, Standard"
           : (data[7] & 3) == 0 ? "version 1 of 12 bytes, the older signalling (HDMI 1.4b)"
                                : "version 1 of 12 bytes, a low-latency field not known";
  if (version == 1 && len == 14)
    return "version 1 of 15 bytes, the older signalling (HDMI 1.4b)";
  if (version == 0 && len == 25)
    return "version 0, the older signalling (HDMI 1.4b)";
  return StringUtils::Format("version {} of {} bytes, not known", version, len + 1);
}

// Hades: "aa bb cc" of n bytes
std::string Hex(const uint8_t* bytes, size_t n)
{
  std::string out;
  for (size_t i = 0; i < n; ++i)
    out += StringUtils::Format("{}{:02x}", i ? " " : "", bytes[i]);
  return out;
}
} // namespace

unsigned int KODI::UTILS::EdidBaseBlockCopy(const std::vector<uint8_t>& edid)
{
  for (size_t block = 1; edid.size() >= 256 && block < edid.size() / 128; ++block)
    if (std::equal(edid.begin(), edid.begin() + 128, edid.begin() + block * 128))
      return static_cast<unsigned int>(block);
  return 0;
}

unsigned int KODI::UTILS::EdidMissingBlocks(const std::vector<uint8_t>& edid)
{
  static constexpr uint8_t magic[8] = {0, 255, 255, 255, 255, 255, 255, 0};
  const size_t size = edid.size();
  if (size < 128 || !std::equal(std::begin(magic), std::end(magic), edid.begin()))
    return 0;
  const int eeodb = HfEeodbCount(edid);
  const size_t counted = (eeodb >= 0 ? static_cast<size_t>(eeodb) : edid[126]) + 1;
  const size_t present = size / 128;
  return counted > present ? static_cast<unsigned int>(counted - present) : 0;
}

std::string KODI::UTILS::EdidShapeOf(const std::vector<uint8_t>& edid)
{
  static constexpr uint8_t magic[8] = {0, 255, 255, 255, 255, 255, 255, 0};
  const size_t size = edid.size();
  const size_t blocks = size / 128;
  std::string out = StringUtils::Format("{} bytes", size);
  if (size < 128 || !std::equal(std::begin(magic), std::end(magic), edid.begin()))
    return out + (size < 128 ? ", no whole block" : ", without the EDID header");
  out += StringUtils::Format(", {} block{}{}; the base block counts {} extension{}", blocks,
                             blocks == 1 ? "" : "s", size % 128 ? " and a part of one" : "",
                             edid[126], edid[126] == 1 ? "" : "s");
  // The HDMI Forum EEODB: the first data block of block 1, extended tag 0x78 (as DRM reads it)
  if (const int eeodb = HfEeodbCount(edid); eeodb >= 0)
    out += StringUtils::Format(", an HDMI Forum EEODB of {} extension{}", eeodb,
                               eeodb == 1 ? "" : "s");
  // Hades: the blocks that it counts and that were not read (EdidMissingBlocks())
  if (const unsigned int missing = EdidMissingBlocks(edid); missing)
    out += StringUtils::Format(
        ", {} block{} that it counts {} not there (the EDID was cut where it was read)", missing,
        missing == 1 ? "" : "s", missing == 1 ? "is" : "are");
  std::vector<std::string> dolbyBlocks;
  // Hades: the vendor-specific video data blocks of another OUI (HDR10+ is 90-84-8B; a Dolby block
  // whose OUI the display left at 00-00-00 is not one)
  std::vector<std::string> otherBlocks;
  out += "; blocks:";
  for (size_t block = 0; block < blocks; ++block)
  {
    const uint8_t* b = edid.data() + block * 128;
    unsigned int sum = 0;
    for (size_t i = 0; i < 128; ++i)
      sum += b[i];
    std::string what;
    if (block == 0)
      what = "base";
    else if (std::equal(edid.begin(), edid.begin() + 128, edid.begin() + block * 128))
      what = "a copy of block 0";
    else if (b[0] == 0x02)
      what = StringUtils::Format("CTA rev {}", b[1]);
    else if (b[0] == 0x70)
      what = "DisplayID";
    else if (b[0] == 0xf0)
      what = "block map";
    else
      what = StringUtils::Format("tag {:02x}", b[0]);
    if (sum % 256)
      what += ", checksum wrong";
    if (block > 0 && block > edid[126])
      what += ", past the extension count";
    if (block > 0 && b[0] == 0x02 && b[1] >= 3)
    {
      const unsigned int end = b[2];
      if (end != 0 && (end < 4 || end > 127))
        what += StringUtils::Format(", its data blocks end at {}", end);
      else
      {
        unsigned int pos = 4;
        for (; pos < end && pos + (b[pos] & 31u) + 1 <= end; pos += (b[pos] & 31u) + 1)
        {
          if ((b[pos] >> 5) != 7 || (b[pos] & 31u) < 4 || b[pos + 1] != 1)
            continue;
          if (b[pos + 2] == 0x46 && b[pos + 3] == 0xd0 && b[pos + 4] == 0)
          {
            if (dolbyBlocks.size() < 4)
              dolbyBlocks.emplace_back(StringUtils::Format("block {} at {}: {} ({})", block, pos,
                                                           Hex(b + pos, (b[pos] & 31u) + 1),
                                                           DolbyBlockKind(b + pos)));
          }
          else if (otherBlocks.size() < 4)
            otherBlocks.emplace_back(
                StringUtils::Format("block {} at {}: OUI {:02X}-{:02X}-{:02X}, {} bytes", block,
                                    pos, b[pos + 4], b[pos + 3], b[pos + 2], (b[pos] & 31u) + 1));
        }
        if (pos < end)
          what += StringUtils::Format(", a data block at {} runs past {}", pos, end);
      }
    }
    if (block < 16)
      out += StringUtils::Format("{} {} {}", block ? ";" : "", block, what);
    else if (block == 16)
      out += StringUtils::Format("; and {} more", blocks - 16);
  }
  // Every place of the Dolby OUI in the bytes, as a Dolby VSVDB has it (46 d0 00)
  std::string places;
  unsigned int count = 0;
  for (size_t i = 0; i + 3 <= size; ++i)
    if (edid[i] == 0x46 && edid[i + 1] == 0xd0 && edid[i + 2] == 0x00 && ++count <= 8)
      places += StringUtils::Format("{}{} (block {}, at {})", places.empty() ? "" : ", ", i,
                                    i / 128, i % 128);
  out += count ? StringUtils::Format("; the Dolby OUI 46 d0 00 at byte {}{}", places,
                                     count > 8 ? StringUtils::Format(" and {} more", count - 8)
                                               : std::string())
               : std::string("; the Dolby OUI 46 d0 00 nowhere");
  for (const auto& block : dolbyBlocks)
    out += "; Dolby VSVDB in " + block;
  for (const auto& block : otherBlocks)
    out += "; another vendor video block in " + block;
  return out;
}

double KODI::UTILS::PqLevelToNits(unsigned int level)
{
  // SMPTE ST 2084 EOTF, with the level of a 12-bit signal over 4095
  constexpr double m1 = 2610.0 / 16384;
  constexpr double m2 = 2523.0 / 4096 * 128;
  constexpr double c1 = 3424.0 / 4096;
  constexpr double c2 = 2413.0 / 4096 * 32;
  constexpr double c3 = 2392.0 / 4096 * 32;
  const double e = std::pow(std::min(level, 4095u) / 4095.0, 1 / m2);
  return 10000 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1 / m1);
}

void CDisplayInfo::DiInfoDeleter::operator()(di_info* p)
{
  di_info_destroy(p);
}

std::unique_ptr<CDisplayInfo> CDisplayInfo::Create(const std::vector<uint8_t>& edid, bool log)
{
  auto info = std::unique_ptr<CDisplayInfo>(new CDisplayInfo(edid));
  if (!info->IsValid())
    return {};

  info->Parse();

  if (log)
    info->LogInfo();

  return info;
}

CDisplayInfo::CDisplayInfo(const std::vector<uint8_t>& edid)
{
  m_info.reset(di_info_parse_edid(edid.data(), edid.size()));
  m_dolbyVideo = ScanDolbyVideo(edid);
  // Hades: a Dolby VSVDB that is seen and not taken counts too (DolbyVisionBlockInvalid()), also
  // where libdisplay-info does not see it (past the extension count of the base block)
  m_dolbyVision = m_dolbyVideo.valid || m_dolbyVideo.seen;
  // Hades: QS where libdisplay-info does not read (Parse()): past the extension count too
  m_rgbQuantizationSelectable = m_dolbyVideo.qs;
  m_baseBlockCopy = EdidBaseBlockCopy(edid);
  m_edidMissingBlocks = KODI::UTILS::EdidMissingBlocks(edid);
  m_edidShape = EdidShapeOf(edid);
  m_edid = edid;
  m_uhd420Only = ScanUhd420Only(edid);
  // Hades: YCbCr 4:2:2 as the kernel reads it, for HDR over the tunnel (EdidYcbcr422.h)
  m_ycbcr422 = EdidDeclaresYcbcr422(edid);
  // Hades: the HDR10+ block of any application version, 0 too (HDR10PlusVersion())
  m_hdr10PlusVersion = Hdr10PlusBlockVersion(edid);
  // Hades: AMD's FreeSync block, read from the raw EDID (FreeSyncMin())
  FreeSyncRange(edid, m_freeSyncMin, m_freeSyncMax);
  // Hades: and what NVIDIA's driver names 4K modes by (GetHdmiVicSink())
  m_hdmiVicSink = HdmiVicSinkOf(edid);
  // Hades: and where the EDID comes from, with the sound formats it declares (GetHdmiPath())
  m_hdmiPath = EdidHdmiPathOf(edid);
  // Hades: and FreeSync over HDMI, by AMD's block (DeclaresFreeSync())
  m_freeSync = EdidDeclaresFreeSync(edid);
}

CDisplayInfo::~CDisplayInfo() = default;

bool CDisplayInfo::IsValid() const
{
  if (!m_info)
    return false;

  // Hades: what libdisplay-info says of an EDID that does not follow CTA-861 or HDMI is a quirk of
  // the device's EDID (a deprecated bit set, a flag that contradicts another), which it reads as the
  // standard says and parsing goes on: no fault of the display, of its link or of Kodi, so not a
  // warning. (An EDID that cannot be read at all gives no m_info, above.)
  const char* error = di_info_get_failure_msg(m_info.get());
  if (error)
  {
    CLog::Log(LOGINFO, "[display-info] quirks of this device's EDID, where it does not follow CTA-861 "
                       "or HDMI; each is read as the standard says, and none is a fault:");
    std::vector<std::string> lines = StringUtils::Split(error, "\n");

    for (const auto& line : lines)
    {
      if (!line.empty())
        CLog::Log(LOGINFO, "[display-info]   {}", line);
    }
  }

  return true;
}

namespace
{
// Hades: what an HDMI Forum block declares (HdmiForumSink): of two (an HF-VSDB and an HF-SCDB), the
// most that either says, and the VRR range of the first that gives one
void TakeHdmiForum(HdmiForumSink& sink, const di_cta_hdmi_scds& scds)
{
  sink.declared = true;
  sink.maxFrlRate = std::max(sink.maxFrlRate, static_cast<unsigned int>(scds.max_frl_rate));
  if (scds.max_tmds_char_rate_mhz > 0)
    sink.maxTmdsMhz =
        std::max(sink.maxTmdsMhz, static_cast<unsigned int>(scds.max_tmds_char_rate_mhz));
  sink.allm |= scds.supports_allm;
  sink.qms |= scds.supports_qms;
  if (scds.vrr_min_hz > 0 && sink.vrrMinHz == 0)
  {
    sink.vrrMinHz = static_cast<unsigned int>(scds.vrr_min_hz);
    sink.vrrMaxHz = scds.vrr_max_hz > 0 ? static_cast<unsigned int>(scds.vrr_max_hz) : 0;
  }
}
} // namespace

void CDisplayInfo::Parse()
{
  char* str = nullptr;

  str = di_info_get_make(m_info.get());
  m_make = str ? str : "unknown";
  free(str);

  str = di_info_get_model(m_info.get());
  m_model = str ? str : "unknown";
  free(str);

  const di_edid* edid = di_info_get_edid(m_info.get());

  const di_edid_ext* const* extensions = di_edid_get_extensions(edid);
  for (const di_edid_ext* extension = *extensions; extension != nullptr;
       extension = *(++extensions))
  {
    di_edid_ext_tag tag = di_edid_ext_get_tag(extension);

    switch (tag)
    {
      case DI_EDID_EXT_CEA:
      {
        const di_edid_cta* cta = di_edid_ext_get_cta(extension);

        const di_cta_data_block* const* blocks = di_edid_cta_get_data_blocks(cta);
        for (const di_cta_data_block* block = *blocks; block != nullptr; block = *(++blocks))
        {
          di_cta_data_block_tag cta_tag = di_cta_data_block_get_tag(block);

          switch (cta_tag)
          {
            case DI_CTA_DATA_BLOCK_DOLBY_VIDEO:
            {
              // Report the connected display's capability, not the current output mode. Which
              // Dolby Vision it takes is read from the raw EDID (see the constructor).
              m_dolbyVision |= di_cta_data_block_get_dolby_video(block) != nullptr;
              break;
            }
            case DI_CTA_DATA_BLOCK_HDR10PLUS:
            {
              // Hades: the highest application version that a block declares (SupportsHDR10Plus());
              // the raw EDID gave it already, version 0 too (the constructor)
              const auto* hdr10Plus = di_cta_data_block_get_hdr10plus(block);
              if (hdr10Plus && hdr10Plus->version > m_hdr10PlusVersion)
                m_hdr10PlusVersion = hdr10Plus->version;
              break;
            }
            case DI_CTA_DATA_BLOCK_VENDOR_HDMI_FORUM:
            {
              // Hades: HDMI VRR (SupportsHdmiVrr()), and all the block declares (GetHdmiForumSink())
              const auto* hf = di_cta_data_block_get_vendor_hdmi_forum(block);
              m_hdmiVrr |= hf && hf->scds.vrr_min_hz > 0;
              // Hades: its range and QMS (HdmiVrrMin())
              if (hf && hf->scds.vrr_min_hz > 0)
              {
                m_hdmiVrrMin = hf->scds.vrr_min_hz;
                m_hdmiVrrMax = hf->scds.vrr_max_hz;
              }
              m_qms |= hf && hf->scds.supports_qms;
              if (hf)
                TakeHdmiForum(m_hdmiForum, hf->scds);
              break;
            }
            case DI_CTA_DATA_BLOCK_HDMI_SINK_CAP:
            {
              const auto* hf = di_cta_data_block_get_hdmi_sink_cap(block);
              m_hdmiVrr |= hf && hf->scds.vrr_min_hz > 0;
              if (hf && hf->scds.vrr_min_hz > 0)
              {
                m_hdmiVrrMin = hf->scds.vrr_min_hz;
                m_hdmiVrrMax = hf->scds.vrr_max_hz;
              }
              m_qms |= hf && hf->scds.supports_qms;
              if (hf)
                TakeHdmiForum(m_hdmiForum, hf->scds);
              break;
            }
            case DI_CTA_DATA_BLOCK_VIDEO_CAP:
            {
              const auto* cap = di_cta_data_block_get_video_cap(block);
              m_rgbQuantizationSelectable |= cap && cap->selectable_rgb_quantization_range;
              break;
            }
            case DI_CTA_DATA_BLOCK_COLORIMETRY:
            {
              m_colorimetry = di_cta_data_block_get_colorimetry(block);

              break;
            }
            case DI_CTA_DATA_BLOCK_HDR_STATIC_METADATA:
            {
              m_hdr_static_metadata = di_cta_data_block_get_hdr_static_metadata(block);

              break;
            }
            default:
              break;
          }
        }

        break;
      }
      default:
        break;
    }
  }
}

void CDisplayInfo::LogInfo() const
{
  CLog::Log(LOGINFO, "[display-info] make: '{}' model: '{}'", m_make, m_model);

  if (m_dolbyVideo.valid)
    CLog::Log(LOGINFO, "[display-info] dolby vision: version {} block of {} bytes, display "
                       "management {}: {}",
              m_dolbyVideo.version, m_dolbyVideo.length + 1,
              m_dolbyVideo.dmVersion ? std::to_string(m_dolbyVideo.dmVersion) + ".x" : "-",
              m_dolbyVideo.ModeUnknown()
                  ? "unrecognized interface"
              : m_dolbyVideo.standard
                  ? (m_dolbyVideo.at2160p60 ? "standard" : "standard, 2160p up to 30 Hz")
              // Hades: (sent where its setting is on: SignalOf(), DVDisplaySignal.h)
              : SupportsLegacyDolbyVisionOnly()
                  ? (m_dolbyVideo.hdmi14b
                         ? "older signalling (HDMI 1.4b), sent only where \"Dolby Vision for older "
                           "TVs (HDMI 1.4b)\" is on (System > Dolby Vision) and the driver can"
                     : m_dolbyVideo.hdmi14bAsked
                         ? "older signalling (HDMI 1.4b), not sent (the display does not let the "
                           "source select the RGB range)"
                         : "older signalling (HDMI 1.4b), not sent")
                  : "without the standard mode");
  else if (m_dolbyVision)
    CLog::Log(LOGINFO, "[display-info] dolby vision: not taken (its block is in an EDID block that "
                       "is not valid, or there are several different ones, or one too short)");
  // Hades: what of the EDID was not read
  if (m_dolbyVideo.skippedBlocks)
    CLog::Log(LOGINFO, "[display-info] {} EDID block{} not valid, and nothing of {} is taken",
              m_dolbyVideo.skippedBlocks, m_dolbyVideo.skippedBlocks == 1 ? " is" : "s are",
              m_dolbyVideo.skippedBlocks == 1 ? "it" : "them");
  if (m_dolbyVideo.dolbyCopies)
    CLog::Log(LOGINFO, "[display-info] dolby vision: the block is {} more time{} in the EDID, the "
                       "same bytes, and counts once",
              m_dolbyVideo.dolbyCopies, m_dolbyVideo.dolbyCopies == 1 ? "" : "s");
  if (m_baseBlockCopy)
    CLog::Log(LOGWARNING,
              "[display-info] block {} of the EDID is a copy of block 0: the EDID was not read "
              "whole (a read of its segments that gave the first blocks again), and blocks of the "
              "display may be missing; the output is probed again when a video starts",
              m_baseBlockCopy);
  // Hades: an EDID cut where it was read (EdidMissingBlocks())
  if (m_edidMissingBlocks)
    CLog::Log(LOGWARNING,
              "[display-info] the EDID counts {} block{} more than were read: it was cut where it "
              "was read (by the driver), and what {} hold{} is not known",
              m_edidMissingBlocks, m_edidMissingBlocks == 1 ? "" : "s",
              m_edidMissingBlocks == 1 ? "that block" : "those blocks",
              m_edidMissingBlocks == 1 ? "s" : "");
  if (m_dolbyVideo.skippedBlocks || m_dolbyVideo.dolbyCopies || m_baseBlockCopy ||
      m_edidMissingBlocks)
    CLog::Log(LOGINFO, "[display-info] EDID: {}", m_edidShape);

  if (m_dolbyVideo.valid && m_dolbyVideo.lowLatency)
  {
    // Hades: what the display offers for Dolby Vision Low-Latency (read, not used)
    const DolbyVideoBlock& dv = m_dolbyVideo;
    const bool pq = dv.version == 2;
    const double black = pq ? PqLevelToNits(dv.targetMinPq) : dv.targetMinNits;
    const double peak = pq ? PqLevelToNits(dv.targetMaxPq) : dv.targetMaxNits;
    std::string hdmi;
    if (dv.lowLatencyHdmi)
      hdmi = dv.lowLatency444Bits ? StringUtils::Format(", LL-HDMI (4:4:4 at {} bits)",
                                                        dv.lowLatency444Bits)
                                  : std::string(", LL-HDMI");
    CLog::Log(LOGINFO,
              "[display-info] dolby vision low-latency: YCbCr 4:2:2 12-bit{}; target {:.4f} to "
              "{:.1f} cd/m2{}; primaries r {:.4f},{:.4f} g {:.4f},{:.4f} b {:.4f},{:.4f}; "
              "backlight control: {}",
              hdmi, black, peak,
              pq ? StringUtils::Format(" (PQ {} to {})", dv.targetMinPq, dv.targetMaxPq)
                 : std::string(),
              dv.redX, dv.redY, dv.greenX, dv.greenY, dv.blueX, dv.blueY,
              dv.backlightControl ? StringUtils::Format("yes, from {} cd/m2", dv.backlightMinNits)
                                  : std::string("no"));
  }

  // Hades: HDR10+ and HDMI VRR, as the output reads them
  if (m_hdr10PlusVersion >= 0)
    CLog::Log(LOGINFO, "[display-info] hdr10+: application version {}{}", m_hdr10PlusVersion,
              m_hdr10PlusVersion == 0 ? " (only metadata of version 0 go out to it)" : "");
  if (m_hdmiVrr)
    CLog::Log(LOGINFO, "[display-info] hdmi vrr: declared");
  // Hades: what the display declares of variable refresh, which an LG TV changes with its VRR,
  // FreeSync and QMS settings (for "Video at its own rate with VRR")
  CLog::Log(LOGINFO, "[display-info] variable refresh: HDMI VRR {}; QMS {}; AMD FreeSync {}",
            m_hdmiVrrMin > 0 ? StringUtils::Format("{} to {} Hz", m_hdmiVrrMin, m_hdmiVrrMax)
                             : std::string("not declared"),
            m_qms ? "declared" : "not declared",
            m_freeSyncMin > 0 ? StringUtils::Format("{} to {} Hz", m_freeSyncMin, m_freeSyncMax)
                              : std::string("not declared"));
  // Hades: what its HDMI Forum block and AMD's block declare, as the player information says it
  if (m_hdmiForum.declared)
    CLog::Log(LOGINFO,
              "[display-info] hdmi forum block: FRL rate {} (0: TMDS only), TMDS up to {} MHz, "
              "ALLM {}, QMS {}, VRR {}",
              m_hdmiForum.maxFrlRate, m_hdmiForum.maxTmdsMhz ? m_hdmiForum.maxTmdsMhz : 340u,
              m_hdmiForum.allm ? "yes" : "no", m_hdmiForum.qms ? "yes" : "no",
              !m_hdmiForum.vrrMinHz ? std::string("none")
              : m_hdmiForum.vrrMaxHz
                  ? StringUtils::Format("{} to {} Hz", m_hdmiForum.vrrMinHz, m_hdmiForum.vrrMaxHz)
                  : StringUtils::Format("from {} Hz", m_hdmiForum.vrrMinHz));
  if (m_freeSync)
    CLog::Log(LOGINFO, "[display-info] freesync: declared (AMD's block)");
  // Hades: where the EDID comes from (EdidHdmiPath.h): through a sound bar, an AV receiver or a switch, what it
  // declares (the Dolby Vision block, the sound formats, the FRL) is that device's, which can differ from the TV's own
  if (m_hdmiPath.Between() > 0)
    CLog::Log(LOGINFO,
              "[display-info] hdmi address {}: this EDID comes through {} device{} between the "
              "source and the "
              "display (a sound bar, an AV receiver or a switch): its Dolby Vision block, sound "
              "formats and FRL are "
              "what that device passes on, which can differ from the display's own",
              m_hdmiPath.AddressText(), m_hdmiPath.Between(), m_hdmiPath.Between() == 1 ? "" : "s");
  else if (m_hdmiPath.Between() == 0)
    CLog::Log(LOGINFO,
              "[display-info] hdmi address {}: the source is on an input of the display itself",
              m_hdmiPath.AddressText());
  else if (m_hdmiPath.address != EdidHdmiPath::NONE)
    CLog::Log(LOGINFO, "[display-info] hdmi address {}: says nothing of where the source is",
              m_hdmiPath.AddressText());
  {
    const std::string audio = m_hdmiPath.AudioText();
    CLog::Log(LOGINFO, "[display-info] sound formats declared: {}", audio.empty() ? "none" : audio);
  }

  if (m_hdr_static_metadata)
  {
    CLog::Log(LOGINFO, "[display-info] supports hdr static metadata type1: {}",
              m_hdr_static_metadata->descriptors->type1);

    CLog::Log(LOGINFO, "[display-info] supported eotf:");
    CLog::Log(LOGINFO, "[display-info]   traditional sdr: {}",
              m_hdr_static_metadata->eotfs->traditional_sdr);
    CLog::Log(LOGINFO, "[display-info]   traditional hdr: {}",
              m_hdr_static_metadata->eotfs->traditional_hdr);
    CLog::Log(LOGINFO, "[display-info]   pq:              {}", m_hdr_static_metadata->eotfs->pq);
    CLog::Log(LOGINFO, "[display-info]   hlg:             {}", m_hdr_static_metadata->eotfs->hlg);

    CLog::Log(LOGINFO, "[display-info] luma min: '{}' avg: '{}' max: '{}'",
              m_hdr_static_metadata->desired_content_min_luminance,
              m_hdr_static_metadata->desired_content_max_frame_avg_luminance,
              m_hdr_static_metadata->desired_content_max_luminance);
  }

  if (m_colorimetry)
  {
    CLog::Log(LOGINFO, "[display-info] supported colorimetry:");
    CLog::Log(LOGINFO, "[display-info]   xvycc_601:   {}", m_colorimetry->xvycc_601);
    CLog::Log(LOGINFO, "[display-info]   xvycc_709:   {}", m_colorimetry->xvycc_709);
    CLog::Log(LOGINFO, "[display-info]   sycc_601:    {}", m_colorimetry->sycc_601);
    CLog::Log(LOGINFO, "[display-info]   opycc_601:   {}", m_colorimetry->opycc_601);
    CLog::Log(LOGINFO, "[display-info]   oprgb:       {}", m_colorimetry->oprgb);
    CLog::Log(LOGINFO, "[display-info]   bt2020_cycc: {}", m_colorimetry->bt2020_cycc);
    CLog::Log(LOGINFO, "[display-info]   bt2020_ycc:  {}", m_colorimetry->bt2020_ycc);
    CLog::Log(LOGINFO, "[display-info]   bt2020_rgb:  {}", m_colorimetry->bt2020_rgb);
    CLog::Log(LOGINFO, "[display-info]   st2113_rgb:  {}", m_colorimetry->st2113_rgb);
    CLog::Log(LOGINFO, "[display-info]   ictcp:       {}", m_colorimetry->ictcp);
  }
}

float CDisplayInfo::DesiredContentMaxLuminance() const
{
  return m_hdr_static_metadata ? m_hdr_static_metadata->desired_content_max_luminance : 0.0f;
}

bool CDisplayInfo::SupportsHDRStaticMetadataType1() const
{
  if (!m_hdr_static_metadata)
    return false;

  return m_hdr_static_metadata->descriptors->type1;
}

bool CDisplayInfo::SupportsEOTF(Eotf eotf) const
{
  if (!m_hdr_static_metadata)
    return false;

  switch (eotf)
  {
    case Eotf::TRADITIONAL_SDR:
      return m_hdr_static_metadata->eotfs->traditional_sdr;
    case Eotf::TRADITIONAL_HDR:
      return m_hdr_static_metadata->eotfs->traditional_hdr;
    case Eotf::PQ:
      return m_hdr_static_metadata->eotfs->pq;
    case Eotf::HLG:
      return m_hdr_static_metadata->eotfs->hlg;
    default:
      return false;
  }
}

bool CDisplayInfo::SupportsColorimetry(Colorimetry colorimetry) const
{
  if (!m_colorimetry)
    return false;

  switch (colorimetry)
  {
    case Colorimetry::SMPTE_170M_YCC:
    case Colorimetry::BT709_YCC:
      return true; // baseline HDMI, all sinks support these
    case Colorimetry::XVYCC_601:
      return m_colorimetry->xvycc_601;
    case Colorimetry::XVYCC_709:
      return m_colorimetry->xvycc_709;
    case Colorimetry::SYCC_601:
      return m_colorimetry->sycc_601;
    case Colorimetry::OPYCC_601:
      return m_colorimetry->opycc_601;
    case Colorimetry::OPRGB:
      return m_colorimetry->oprgb;
    case Colorimetry::BT2020_CYCC:
      return m_colorimetry->bt2020_cycc;
    case Colorimetry::BT2020_YCC:
      return m_colorimetry->bt2020_ycc;
    case Colorimetry::BT2020_RGB:
      return m_colorimetry->bt2020_rgb;
    case Colorimetry::ST2113_RGB:
    // Hades: DCI-P3 RGB (D65 or theater) is what CTA-861-H names SMPTE ST 2113 RGB ("DCI-P3" before it)
    case Colorimetry::DCI_P3_RGB_D65:
    case Colorimetry::DCI_P3_RGB_THEATER:
      return m_colorimetry->st2113_rgb;
    case Colorimetry::ICTCP:
      return m_colorimetry->ictcp;
    default:
      return false;
  }
}
