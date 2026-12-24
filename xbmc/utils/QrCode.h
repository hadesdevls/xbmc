/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <vector>

/*!
 * \brief A QR code (ISO/IEC 18004) of a short text, for a phone to read from the screen
 *
 * Byte mode, error correction level M (15 % of the code may be unreadable), the smallest version
 * that holds the text, up to version 25 (117 modules a side, 997 bytes), and the mask with the
 * least penalty. Nothing else of the standard is written. Pure code: no file, no network.
 */
namespace KODI::UTILS::QR
{

struct Code
{
  int version = 0; //!< 1 to 25; 0: there is no code
  int size = 0; //!< modules a side, without the quiet zone
  std::vector<uint8_t> dark; //!< size * size, row by row: 1 is a dark module
  bool At(int x, int y) const { return dark[static_cast<size_t>(y) * size + x] != 0; }
};

constexpr int MAX_VERSION = 25;
//! light modules that the standard asks for around the code
constexpr int QUIET_ZONE = 4;

namespace DETAIL
{
// Table 9, level M: the error correction codewords of a block, and the blocks
constexpr std::array<uint8_t, MAX_VERSION> ECC{10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22,
                                               24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28};
constexpr std::array<uint8_t, MAX_VERSION> BLOCKS{1, 1,  1,  2,  2,  4,  4,  4,  5,  5,  5,  8, 9,
                                                  9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21};

constexpr int Size(int version)
{
  return 17 + 4 * version;
}

//! The centres of the alignment patterns, on either axis (Annex E)
inline std::vector<int> Alignment(int version)
{
  if (version == 1)
    return {};
  const int count = version / 7 + 2;
  const int last = Size(version) - 7;
  // (even steps from the last one back, as wide as fit between it and 6; no version up to 25 is
  // an exception to it)
  const int step = (last - 6 + 2 * (count - 1) - 1) / (2 * (count - 1)) * 2;
  std::vector<int> centres(count);
  for (int i = count - 1, at = last; i > 0; --i, at -= step)
    centres[i] = at;
  centres[0] = 6;
  return centres;
}

//! Modules that carry codewords, in bits (the ones left over included)
inline int RawBits(int version)
{
  const int size = Size(version);
  int bits = size * size - 3 * 64 - 2 * (size - 16) - 31; // finders, timing, format
  if (version >= 7)
    bits -= 36;
  if (const int n = static_cast<int>(Alignment(version).size()); n > 0)
    bits -= (n * n - 3) * 25 - 2 * (n - 2) * 5; // (those over a timing pattern share 5 with it)
  return bits;
}

inline int DataCodewords(int version)
{
  return RawBits(version) / 8 - ECC[version - 1] * BLOCKS[version - 1];
}

//! Multiplication in GF(256) modulo x^8 + x^4 + x^3 + x^2 + 1
constexpr uint8_t Multiply(uint8_t a, uint8_t b)
{
  unsigned int r = 0;
  for (int i = 7; i >= 0; --i)
    r = (r << 1) ^ ((r >> 7) * 0x11D) ^ (((b >> i) & 1U) * a);
  return static_cast<uint8_t>(r);
}

//! The Reed-Solomon codewords of a block
inline std::vector<uint8_t> Correction(const std::vector<uint8_t>& data, int count)
{
  // the generator, (x - 2^0) (x - 2^1) ..., without its first coefficient, which is 1
  std::vector<uint8_t> generator(count, 0);
  generator.back() = 1;
  uint8_t root = 1;
  for (int i = 0; i < count; ++i)
  {
    for (int j = 0; j < count; ++j)
      generator[j] = Multiply(generator[j], root) ^ (j + 1 < count ? generator[j + 1] : 0);
    root = Multiply(root, 2);
  }
  std::vector<uint8_t> rest(count, 0);
  for (const uint8_t byte : data)
  {
    const uint8_t factor = byte ^ rest.front();
    rest.erase(rest.begin());
    rest.push_back(0);
    for (int j = 0; j < count; ++j)
      rest[j] ^= Multiply(generator[j], factor);
  }
  return rest;
}

//! The 15 bits of the format: level M and the mask, protected and masked (7.9)
constexpr int Format(int mask)
{
  const int data = mask; // (level M is 00)
  int rest = data;
  for (int i = 0; i < 10; ++i)
    rest = (rest << 1) ^ ((rest >> 9) * 0x537);
  return (data << 10 | rest) ^ 0x5412;
}

//! The 18 bits of the version, for version 7 and up (7.10)
constexpr int Version(int version)
{
  int rest = version;
  for (int i = 0; i < 12; ++i)
    rest = (rest << 1) ^ ((rest >> 11) * 0x1F25);
  return version << 12 | rest;
}

constexpr bool Masked(int mask, int x, int y)
{
  switch (mask)
  {
    case 0:
      return (x + y) % 2 == 0;
    case 1:
      return y % 2 == 0;
    case 2:
      return x % 3 == 0;
    case 3:
      return (x + y) % 3 == 0;
    case 4:
      return (x / 3 + y / 2) % 2 == 0;
    case 5:
      return x * y % 2 + x * y % 3 == 0;
    case 6:
      return (x * y % 2 + x * y % 3) % 2 == 0;
    default:
      return ((x + y) % 2 + x * y % 3) % 2 == 0;
  }
}

class CMatrix
{
public:
  explicit CMatrix(int version) : m_version(version), m_size(Size(version))
  {
    m_dark.assign(static_cast<size_t>(m_size) * m_size, 0);
    m_fixed = m_dark;
    // timing, finders with their separators, alignment
    for (int i = 0; i < m_size; ++i)
    {
      Fix(6, i, i % 2 == 0);
      Fix(i, 6, i % 2 == 0);
    }
    Finder(3, 3);
    Finder(m_size - 4, 3);
    Finder(3, m_size - 4);
    const std::vector<int> centres = Alignment(version);
    for (const int cy : centres)
      for (const int cx : centres)
        if (!(cx == 6 && cy == 6) && !(cx == 6 && cy == m_size - 7) &&
            !(cx == m_size - 7 && cy == 6))
          for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx)
              Fix(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
    SetFormat(0); // (their place, before the codewords are drawn around them)
    if (version >= 7)
    {
      const int bits = Version(version);
      for (int i = 0; i < 18; ++i)
      {
        const bool dark = (bits >> i & 1) != 0;
        Fix(m_size - 11 + i % 3, i / 3, dark);
        Fix(i / 3, m_size - 11 + i % 3, dark);
      }
    }
  }

  //! The codewords, in columns two modules wide from the right edge, up and down by turns
  void Draw(const std::vector<uint8_t>& codewords)
  {
    size_t bit = 0;
    bool up = true;
    for (int right = m_size - 1; right >= 1; right -= 2, up = !up)
    {
      if (right == 6) // (the column of the vertical timing pattern)
        right = 5;
      for (int i = 0; i < m_size; ++i)
        for (int j = 0; j < 2; ++j)
        {
          const int x = right - j;
          const int y = up ? m_size - 1 - i : i;
          if (m_fixed[Index(x, y)] || bit >= codewords.size() * 8)
            continue;
          m_dark[Index(x, y)] = codewords[bit / 8] >> (7 - bit % 8) & 1;
          ++bit;
        }
    }
  }

  void Mask(int mask)
  {
    for (int y = 0; y < m_size; ++y)
      for (int x = 0; x < m_size; ++x)
        if (!m_fixed[Index(x, y)] && Masked(mask, x, y))
          m_dark[Index(x, y)] ^= 1;
  }

  void SetFormat(int mask)
  {
    const int bits = Format(mask);
    const auto bit = [bits](int i) { return (bits >> i & 1) != 0; };
    for (int i = 0; i <= 5; ++i)
      Fix(8, i, bit(i));
    Fix(8, 7, bit(6));
    Fix(8, 8, bit(7));
    Fix(7, 8, bit(8));
    for (int i = 9; i < 15; ++i)
      Fix(14 - i, 8, bit(i));
    for (int i = 0; i < 8; ++i)
      Fix(m_size - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; ++i)
      Fix(8, m_size - 15 + i, bit(i));
    Fix(8, m_size - 8, true);
  }

  //! What makes a mask hard to read (7.8.3)
  int Penalty() const
  {
    int penalty = 0;
    int dark = 0;
    for (int line = 0; line < m_size; ++line)
      for (const bool row : {true, false})
      {
        const auto at = [this, line, row](int i)
        { return m_dark[row ? Index(i, line) : Index(line, i)] != 0; };
        int run = 1;
        for (int i = 1; i <= m_size; ++i)
        {
          if (i < m_size && at(i) == at(i - 1))
          {
            ++run;
            continue;
          }
          if (run >= 5)
            penalty += run - 2;
          run = 1;
        }
        // 1:1:3:1:1 with four light modules on a side
        constexpr std::array<int, 11> FINDER{1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0};
        for (int i = 0; i + 11 <= m_size; ++i)
        {
          bool forward = true;
          bool backward = true;
          for (int k = 0; k < 11; ++k)
          {
            forward = forward && at(i + k) == (FINDER[k] == 1);
            backward = backward && at(i + k) == (FINDER[10 - k] == 1);
          }
          penalty += (forward ? 40 : 0) + (backward ? 40 : 0);
        }
      }
    for (int y = 0; y < m_size; ++y)
      for (int x = 0; x < m_size; ++x)
      {
        const int here = m_dark[Index(x, y)];
        dark += here;
        if (x + 1 < m_size && y + 1 < m_size && here == m_dark[Index(x + 1, y)] &&
            here == m_dark[Index(x, y + 1)] && here == m_dark[Index(x + 1, y + 1)])
          penalty += 3;
      }
    const int total = m_size * m_size;
    return penalty + std::abs(dark * 20 - total * 10) / total * 10;
  }

  Code Take() && { return {m_version, m_size, std::move(m_dark)}; }

private:
  size_t Index(int x, int y) const { return static_cast<size_t>(y) * m_size + x; }
  void Fix(int x, int y, bool dark)
  {
    m_dark[Index(x, y)] = dark ? 1 : 0;
    m_fixed[Index(x, y)] = 1;
  }
  void Finder(int cx, int cy)
  {
    for (int dy = -4; dy <= 4; ++dy)
      for (int dx = -4; dx <= 4; ++dx)
        if (const int x = cx + dx, y = cy + dy; x >= 0 && x < m_size && y >= 0 && y < m_size)
        {
          const int ring = std::max(std::abs(dx), std::abs(dy));
          Fix(x, y, ring != 2 && ring != 4);
        }
  }

  int m_version;
  int m_size;
  std::vector<uint8_t> m_dark;
  std::vector<uint8_t> m_fixed;
};

//! The codewords of a text: its bits, the padding, the correction, by blocks in turns (7.4 to 7.6)
inline std::vector<uint8_t> Codewords(std::string_view text, int version)
{
  const int capacity = DataCodewords(version);
  std::vector<uint8_t> data;
  int used = 0;
  const auto put = [&data, &used](unsigned int value, int bits)
  {
    for (int i = bits - 1; i >= 0; --i, ++used)
    {
      if (used % 8 == 0)
        data.push_back(0);
      data.back() |= static_cast<uint8_t>((value >> i & 1U) << (7 - used % 8));
    }
  };
  put(4, 4); // byte mode
  put(static_cast<unsigned int>(text.size()), version < 10 ? 8 : 16);
  for (const char c : text)
    put(static_cast<uint8_t>(c), 8);
  put(0, std::min(4, capacity * 8 - used));
  for (int i = 0; static_cast<int>(data.size()) < capacity; ++i)
    data.push_back(i % 2 == 0 ? 0xEC : 0x11);

  const int blocks = BLOCKS[version - 1];
  const int correction = ECC[version - 1];
  const int shortLength = capacity / blocks;
  const int longBlocks = capacity % blocks; // the last ones hold one more
  std::vector<std::vector<uint8_t>> parts, checks;
  for (int i = 0, at = 0; i < blocks; ++i)
  {
    const int length = shortLength + (i >= blocks - longBlocks ? 1 : 0);
    parts.emplace_back(data.begin() + at, data.begin() + at + length);
    checks.push_back(Correction(parts.back(), correction));
    at += length;
  }
  std::vector<uint8_t> out;
  for (int i = 0; i <= shortLength; ++i)
    for (const auto& part : parts)
      if (i < static_cast<int>(part.size()))
        out.push_back(part[i]);
  for (int i = 0; i < correction; ++i)
    for (const auto& check : checks)
      out.push_back(check[i]);
  return out;
}
} // namespace DETAIL

//! The bytes of text that a version holds
inline int Capacity(int version)
{
  return DETAIL::DataCodewords(version) - (version < 10 ? 2 : 3);
}

//! The code of a text; one without modules (version 0) where it does not fit
inline Code Encode(std::string_view text)
{
  int version = 1;
  while (version <= MAX_VERSION && static_cast<int>(text.size()) > Capacity(version))
    ++version;
  if (version > MAX_VERSION)
    return {};
  const std::vector<uint8_t> codewords = DETAIL::Codewords(text, version);
  Code best;
  int least = INT_MAX;
  for (int mask = 0; mask < 8; ++mask)
  {
    DETAIL::CMatrix matrix(version);
    matrix.Draw(codewords);
    matrix.Mask(mask);
    matrix.SetFormat(mask);
    if (const int penalty = matrix.Penalty(); penalty < least)
    {
      least = penalty;
      best = std::move(matrix).Take();
    }
  }
  return best;
}

} // namespace KODI::UTILS::QR
