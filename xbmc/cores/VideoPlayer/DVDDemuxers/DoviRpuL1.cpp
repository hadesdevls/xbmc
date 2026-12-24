/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DoviRpuL1.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace KODI::DOVI
{
namespace
{

class CBits
{
public:
  CBits(const uint8_t* data, size_t size) : m_data(data), m_bits(size * 8) {}

  uint64_t Get(int n)
  {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i)
    {
      if (m_pos >= m_bits)
      {
        m_over = true;
        return 0;
      }
      v = (v << 1) | ((m_data[m_pos >> 3] >> (7 - (m_pos & 7))) & 1);
      ++m_pos;
    }
    return v;
  }
  bool Flag() { return Get(1) != 0; }
  //! ue(v), up to 63 leading zeros; a longer one is damage
  uint64_t Ue()
  {
    int zeros = 0;
    while (!Flag())
    {
      if (m_over || ++zeros > 63)
      {
        m_over = true;
        return 0;
      }
    }
    if (zeros == 0)
      return 0;
    return ((uint64_t{1} << zeros) - 1) + Get(zeros);
  }
  int64_t Se()
  {
    const uint64_t k = Ue();
    return (k & 1) ? static_cast<int64_t>((k + 1) / 2) : -static_cast<int64_t>(k / 2);
  }
  void Skip(uint64_t n)
  {
    if (n > m_bits - std::min(m_pos, m_bits))
    {
      m_pos = m_bits;
      m_over = true;
      return;
    }
    m_pos += n;
  }
  void Align() { Skip((8 - (m_pos & 7)) & 7); }
  size_t Pos() const { return m_pos; }
  size_t Left() const { return m_pos < m_bits ? m_bits - m_pos : 0; }
  bool Over() const { return m_over; }

private:
  const uint8_t* m_data;
  size_t m_bits;
  size_t m_pos = 0;
  bool m_over = false;
};

//! CRC-32/MPEG-2 (polynomial 0x04C11DB7, not reflected, initial value 0xFFFFFFFF), the RPU's CRC: over the
//! payload and its stored CRC it comes to 0
uint32_t Crc32Mpeg2(const uint8_t* data, size_t size)
{
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < size; ++i)
  {
    crc ^= static_cast<uint32_t>(data[i]) << 24;
    for (int b = 0; b < 8; ++b)
      crc = (crc & 0x80000000) ? (crc << 1) ^ 0x04C11DB7 : crc << 1;
  }
  return crc;
}

struct Coef
{
  bool isFloat = false;
  int log2Denom = 0;
};

void SkipUeCoef(CBits& b, const Coef& c)
{
  if (c.isFloat)
    b.Skip(32);
  else
  {
    b.Ue();
    b.Skip(c.log2Denom);
  }
}

void SkipSeCoef(CBits& b, const Coef& c)
{
  if (c.isFloat)
    b.Skip(32);
  else
  {
    b.Se();
    b.Skip(c.log2Denom);
  }
}

constexpr int MAX_DM_ID = 15;
constexpr int MAX_PIVOTS = 9;

} // namespace

RpuResult ReadL1FromHevcNal(const uint8_t* nal, size_t size, L1& out)
{
  // the NAL header (type 62), then the RPU's prefix byte 0x19
  if (size < 2 + 1 + 5 || ((nal[0] >> 1) & 0x3f) != 62)
    return RpuResult::INVALID;
  std::vector<uint8_t> rbsp;
  rbsp.reserve(size);
  int zeros = 0;
  for (size_t i = 2; i < size; ++i)
  {
    if (zeros >= 2 && nal[i] == 3)
    {
      zeros = 0;
      continue;
    }
    zeros = nal[i] == 0 ? zeros + 1 : 0;
    rbsp.push_back(nal[i]);
  }
  if (rbsp.empty() || rbsp[0] != 25)
    return RpuResult::INVALID;
  const uint8_t* rpu = rbsp.data() + 1;
  size_t rpuSize = rbsp.size() - 1;
  while (rpuSize && !rpu[rpuSize - 1])
    --rpuSize;
  if (rpuSize < 5)
    return RpuResult::INVALID;

  CBits b(rpu, rpuSize);
  if (b.Get(6) != 2) // rpu_type
    return RpuResult::INVALID;
  const unsigned int rpuFormat = static_cast<unsigned int>(b.Get(11));
  b.Skip(4 + 4); // vdr_rpu_profile, vdr_rpu_level
  if (!b.Flag()) // vdr_seq_info_present_flag
    return RpuResult::INVALID;
  b.Skip(1); // chroma_resampling_explicit_filter_flag
  Coef coef;
  const uint64_t coefType = b.Get(2);
  if (coefType == 0)
  {
    const uint64_t denom = b.Ue();
    if (denom < 13 || denom > 32)
      return RpuResult::INVALID;
    coef.log2Denom = static_cast<int>(denom);
  }
  else if (coefType == 1)
    coef.isFloat = true;
  else
    return RpuResult::INVALID;
  b.Skip(2 + 1); // vdr_rpu_normalized_idc, bl_video_full_range_flag
  if ((rpuFormat & 0x700) != 0)
    return RpuResult::INVALID;
  const uint64_t blDepth = b.Ue() + 8;
  const uint64_t elDepth = (b.Ue() & 0xFF) + 8; // (ext_mapping_idc in its upper bits)
  const uint64_t vdrDepth = b.Ue() + 8;
  if (blDepth > 16 || elDepth > 16 || vdrDepth > 16)
    return RpuResult::INVALID;
  b.Skip(1); // spatial_resampling_filter_flag
  const uint64_t dmCompression = b.Get(3);
  b.Skip(1); // el_spatial_resampling_filter_flag
  const bool disableResidual = b.Flag();
  if (dmCompression > 1)
    return RpuResult::INVALID;
  const bool dmPresent = b.Flag();
  if (dmCompression && !dmPresent)
    return RpuResult::INVALID;
  const bool usePrev = b.Flag();
  const bool useNlq = !disableResidual;

  if (usePrev)
  {
    if (b.Ue() > MAX_DM_ID) // prev_vdr_rpu_id
      return RpuResult::INVALID;
  }
  else
  {
    if (b.Ue() > MAX_DM_ID) // vdr_rpu_id
      return RpuResult::INVALID;
    b.Ue(); // mapping_color_space
    b.Ue(); // mapping_chroma_format_idc
    int pivots[3];
    for (int& p : pivots)
    {
      const uint64_t n = b.Ue() + 2;
      if (n > MAX_PIVOTS)
        return RpuResult::INVALID;
      p = static_cast<int>(n);
      b.Skip(n * blDepth);
    }
    if (useNlq)
    {
      if (b.Get(3) != 0) // nlq_method_idc: only the linear dead zone is defined
        return RpuResult::INVALID;
      b.Skip(2 * blDepth);
    }
    // the payload below is for one partition; more than one is not known to exist
    if (b.Ue() != 0 || b.Ue() != 0)
      return RpuResult::INVALID;
    for (const int p : pivots)
    {
      for (int i = 0; i < p - 1; ++i)
      {
        const uint64_t mappingIdc = b.Ue();
        if (mappingIdc == 0) // polynomial
        {
          const uint64_t orderMinus1 = b.Ue();
          if (orderMinus1 > 1)
            return RpuResult::INVALID;
          if (orderMinus1 == 0 && b.Flag()) // linear_interp_flag: not documented
            return RpuResult::INVALID;
          for (uint64_t k = 0; k <= orderMinus1 + 1; ++k)
            SkipSeCoef(b, coef);
        }
        else if (mappingIdc == 1) // MMR
        {
          const uint64_t orderMinus1 = b.Get(2);
          if (orderMinus1 > 2)
            return RpuResult::INVALID;
          SkipSeCoef(b, coef);
          for (uint64_t j = 0; j < (orderMinus1 + 1) * 7; ++j)
            SkipSeCoef(b, coef);
        }
        else
          return RpuResult::INVALID;
        if (b.Over())
          return RpuResult::INVALID;
      }
    }
    if (useNlq)
    {
      for (int c = 0; c < 3; ++c)
      {
        b.Skip(elDepth); // nlq_offset
        SkipUeCoef(b, coef); // vdr_in_max
        SkipUeCoef(b, coef); // linear_deadzone_slope
        SkipUeCoef(b, coef); // linear_deadzone_threshold
      }
    }
  }

  bool found = false;
  L1 l1;
  if (dmPresent)
  {
    const uint64_t affected = b.Ue();
    const uint64_t current = b.Ue();
    if (affected > MAX_DM_ID || affected != current)
      return RpuResult::INVALID;
    b.Ue(); // scene_refresh_flag
    if (!dmCompression)
    {
      b.Skip(9 * 16 + 3 * 32 + 9 * 16); // YCC to RGB matrix and offsets, RGB to LMS matrix
      b.Skip(16 + 16 + 16 + 32); // signal_eotf and its parameters
      const uint64_t depth = b.Get(5);
      if (depth < 8 || depth > 16)
        return RpuResult::INVALID;
      b.Skip(2 + 2 + 2 + 12 + 12 + 10); // colour space .. source_diagonal
    }
    // the extension blocks of CM v2.9, then (when there is room for at least one) those of CM v4.0
    for (int set = 1; set <= 2; ++set)
    {
      if (set == 2 && b.Left() < 3 + 1 + 8 + 32 + 8)
        break;
      uint64_t count = b.Ue();
      if (count > 255)
        return RpuResult::INVALID;
      b.Align();
      while (count--)
      {
        const uint64_t length = b.Ue();
        const uint64_t level = b.Get(8);
        if (b.Over() || length * 8 > b.Left())
          return RpuResult::INVALID;
        const size_t start = b.Pos();
        if (set == 1 && level == 1 && !found)
        {
          if (length * 8 < 36)
            return RpuResult::INVALID;
          l1.minPq = static_cast<uint16_t>(b.Get(12));
          l1.maxPq = static_cast<uint16_t>(b.Get(12));
          l1.avgPq = static_cast<uint16_t>(b.Get(12));
          found = true;
        }
        b.Skip(length * 8 - (b.Pos() - start));
      }
      if (b.Over())
        return RpuResult::INVALID;
    }
  }
  if (b.Over())
    return RpuResult::INVALID;

  // CRC32 and the 0x80 terminator after the payload, with an optional zero byte of padding before them
  const bool aligned = (b.Pos() & 7) == 0;
  b.Align();
  const size_t end = b.Pos() / 8;
  const auto checks = [&](size_t crcAt)
  { return crcAt + 5 <= rpuSize && rpu[crcAt + 4] == 0x80 && Crc32Mpeg2(rpu, crcAt + 4) == 0; };
  if (!checks(end) && !(aligned && end < rpuSize && rpu[end] == 0 && checks(end + 1)))
    return RpuResult::INVALID;
  if (!found)
    return RpuResult::NO_L1;
  out = l1;
  return RpuResult::L1_FOUND;
}

void FindRpuNals(const uint8_t* data,
                 size_t size,
                 int lengthSize,
                 std::vector<std::pair<size_t, size_t>>& nals)
{
  if (!data)
    return;
  if (lengthSize > 0)
  {
    size_t pos = 0;
    while (pos + static_cast<size_t>(lengthSize) <= size)
    {
      size_t len = 0;
      for (int i = 0; i < lengthSize; ++i)
        len = (len << 8) | data[pos + i];
      pos += lengthSize;
      if (len == 0 || len > size - pos)
        return;
      if (len >= 2 && ((data[pos] >> 1) & 0x3f) == 62)
        nals.emplace_back(pos, len);
      pos += len;
    }
    return;
  }
  // Annex B: each NAL from after its start code to the next start code (trailing zeros are the RPU reader's)
  size_t i = 0;
  size_t start = SIZE_MAX;
  while (i + 3 <= size)
  {
    if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
    {
      if (start != SIZE_MAX && i > start && ((data[start] >> 1) & 0x3f) == 62)
        nals.emplace_back(start, i - start);
      start = i + 3;
      i += 3;
      continue;
    }
    ++i;
  }
  if (start != SIZE_MAX && start < size && ((data[start] >> 1) & 0x3f) == 62)
    nals.emplace_back(start, size - start);
}

double PqToNits(unsigned int pq12)
{
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = 2523.0 / 4096.0 * 128.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = 2413.0 / 4096.0 * 32.0;
  constexpr double c3 = 2392.0 / 4096.0 * 32.0;
  const double e = std::pow(std::min(pq12, 4095u) / 4095.0, 1.0 / m2);
  return 10000.0 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1.0 / m1);
}

} // namespace KODI::DOVI
