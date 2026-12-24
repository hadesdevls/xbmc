/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HadesScopes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

/*!
 * \file
 * \brief The video analyser for whoever looks at it elsewhere than on the TV ("Hades in your browser"): the numbers of
 *        its graphs in little room, and the picture itself, small and in SDR. Nothing of GL and nothing of Kodi is
 *        here: a host test runs it, and the shader (HadesScopesGL.cpp, SMALL) is held to SmallPixel().
 */
namespace HADES_SCOPES
{

constexpr std::array SMALL_WIDTHS{480, 960, 1440}; //!< the sizes that it is made in: a phone, a computer, all of a screen
constexpr int SMALL_LEAST_HEIGHT = 8; //!< (and as high as it is wide, at most)
constexpr int SMALL_TAPS = 4; //!< samples of the picture each way for each pixel of the small one, at most
constexpr double SMALL_WHITE = 203.0; //!< cd/m2 of HDR that SDR shows as its white (BT.2408)
constexpr double SMALL_KNEE = 0.5; //!< ... and the light from which HDR is taken down into it: 1 is that white

//! The brightest that the small picture leaves room for, cd/m2: what the display gives, where it is known. The same in
//! every frame, or it would change with each scene
inline double SmallPeakOf(double limitNits)
{
  return limitNits > 0.0 ? std::clamp(limitNits, 600.0, 4000.0) : 1000.0;
}
//! ... where 1 is its white
inline double SmallTop(double peakNits)
{
  return std::max(peakNits, SMALL_WHITE * 1.5) / SMALL_WHITE;
}

//! Red, green, blue and nothing of each pixel, the first row the top; empty where there is none
struct SmallPicture
{
  int width = 0;
  int height = 0;
  std::vector<uint32_t> pixels;
};

//! How the small picture is made from one of this signal
struct Small
{
  int width = SMALL_WIDTHS.front();
  int height = 0;
  int taps = SMALL_TAPS;
  std::array<float, CODES> light{}; //!< of each code: 1 is the white of the small picture
  std::array<float, 9> to709{};
  float knee = 1.0f; //!< light from which it is taken down, and the greatest of the picture: both 1 in SDR
  float peak = 1.0f;

  bool operator==(const Small&) const = default;
};

/*!
 * \param width, height of the picture as it is shown
 * \param peakNits the brightest the picture may have, for HDR: what is over the white of SDR is taken down into it
 * \param size which of SMALL_WIDTHS; never wider than the picture is
 */
inline Small SmallOf(const Signal& s, int width, int height, double peakNits, size_t size = 0)
{
  Small small;
  small.width = std::max(SMALL_WIDTHS.front(), std::min(SMALL_WIDTHS[std::min(size, SMALL_WIDTHS.size() - 1)], width));
  small.height = std::clamp(static_cast<int>(std::lround(static_cast<double>(small.width) * height / std::max(width, 1))),
                            SMALL_LEAST_HEIGHT, small.width);
  // (no more samples than the picture has there: a larger one costs little more than a small one)
  small.taps = std::clamp((width + small.width - 1) / small.width, 1, SMALL_TAPS);
  const double white = s.Hdr() ? SMALL_WHITE : s.sdrWhite;
  for (int c = 0; c < CODES; ++c)
    small.light[static_cast<size_t>(c)] = static_cast<float>(NitsOfCode(s, c) / white);
  Mat3 back{};
  const Mat3 to = RgbToXyz(s.primaries);
  Invert(RgbToXyz(Primaries::BT709), back);
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c)
    {
      double sum = 0.0;
      for (int k = 0; k < 3; ++k)
        sum += back[static_cast<size_t>(r * 3 + k)] * to[static_cast<size_t>(k * 3 + c)];
      small.to709[static_cast<size_t>(r * 3 + c)] = static_cast<float>(sum);
    }
  if (s.Hdr())
  {
    small.peak = static_cast<float>(SmallTop(peakNits));
    small.knee = static_cast<float>(SMALL_KNEE);
  }
  return small;
}

/*!
 * \brief Which size the picture is made in: the largest that somebody looks at, once for all of them, and a smaller one
 *        for a while where a larger one takes time from the film. Times in microseconds of a steady clock
 */
class CSmallSize
{
public:
  static constexpr int64_t ASKED_US = 3000000; //!< who asked goes on looking for so long
  static constexpr int64_t REST_US = 60000000; //!< after it took time from the film; twice as long each time it does
  static constexpr int64_t MOST_REST_US = 16 * REST_US;

  void Ask(size_t size, int64_t now) { m_asked[std::min(size, m_asked.size() - 1)] = now; }
  //! none: nobody looks at it
  std::optional<size_t> Now(int64_t now)
  {
    if (m_until && now >= m_until)
    {
      m_most = m_asked.size() - 1;
      m_until = 0;
    }
    for (size_t size = m_asked.size(); size-- > 0;)
      if (now - m_asked[size] < ASKED_US)
        return std::min(size, m_most);
    return {};
  }
  //! One of that size took too long, or a frame came late after it. \return whether it was for its size
  bool Costly(size_t size, int64_t now)
  {
    if (size == 0)
      return false;
    if (size > m_most) // (one that was on its way)
      return true;
    m_most = std::min(m_most, size - 1);
    m_until = now + m_rest;
    m_rest = std::min(m_rest * 2, MOST_REST_US);
    return true;
  }

private:
  std::array<int64_t, SMALL_WIDTHS.size()> m_asked{INT64_MIN / 2, INT64_MIN / 2, INT64_MIN / 2};
  size_t m_most = SMALL_WIDTHS.size() - 1;
  int64_t m_until = 0;
  int64_t m_rest = REST_US;
};

//! The light of the brightest channel as the small picture has it: the same up to the knee, and from there on a curve
//! that starts with the slope of what is below and takes the peak to 1
inline float SmallLight(float knee, float peak, float x)
{
  if (peak <= 1.0f || x <= knee)
    return std::min(x, 1.0f);
  // y = knee + a (1 - (1 - t)^n), with t from the knee to the peak and n so that the slope at the knee is 1
  const float t = std::min((x - knee) / (peak - knee), 1.0f);
  const float n = (peak - knee) / (1.0f - knee);
  return knee + (1.0f - knee) * (1.0f - std::pow(1.0f - t, n));
}

inline float SmallCoded(float light)
{
  light = std::clamp(light, 0.0f, 1.0f);
  return light <= 0.0031308f ? light * 12.92f : 1.055f * std::pow(light, 1.0f / 2.4f) - 0.055f;
}

//! A pixel of the small picture from the codes of the samples that it stands for: red, green and blue of 0 to 255
inline std::array<int, 3> SmallPixel(const Small& small, const std::vector<std::array<int, 3>>& codes)
{
  std::array<float, 3> sum{};
  for (const auto& code : codes)
    for (size_t i = 0; i < 3; ++i)
      sum[i] += small.light[static_cast<size_t>(std::clamp(code[i], 0, CODES - 1))];
  std::array<float, 3> rgb{};
  for (size_t r = 0; r < 3; ++r)
  {
    for (size_t c = 0; c < 3; ++c)
      rgb[r] += small.to709[r * 3 + c] * sum[c] / static_cast<float>(codes.size());
    rgb[r] = std::max(rgb[r], 0.0f);
  }
  const float most = std::max({rgb[0], rgb[1], rgb[2]});
  const float scale = most > 0.0f ? SmallLight(small.knee, small.peak, most) / most : 1.0f;
  std::array<int, 3> out{};
  for (size_t i = 0; i < 3; ++i)
    out[i] = static_cast<int>(SmallCoded(rgb[i] * scale) * 255.0f + 0.5f);
  return out;
}

// ---- the graphs, as numbers

constexpr int NUMBER_COLUMNS = 128; //!< of the waveform
constexpr int NUMBER_LEVELS = 64;
constexpr int NUMBER_BINS = 256; //!< of a histogram
constexpr int NUMBER_CELLS = 64; //!< of the colours, each way

struct Numbers
{
  //! half a byte each, 0 to 15, from black up in each column: the luminance, then red, green and blue
  std::vector<uint8_t> wave;
  std::vector<uint8_t> histogram; //!< of the brightest channel, a byte a bin
  std::vector<uint8_t> histogramIn; //!< ... of the picture before it is mapped, or empty
  std::vector<uint8_t> chart; //!< half a byte a cell, from the bottom left
  std::vector<std::array<float, 2>> curve; //!< CurveNumbers(), or empty
};

//! A count as something to be seen: few of them already show, and many do not hide the rest
inline double Seen(double count, double most)
{
  return count <= 0.0 || most <= 0.0 ? 0.0 : std::sqrt(std::min(count / most, 1.0));
}

inline std::vector<uint8_t> HistogramNumbers(const uint32_t* acc)
{
  std::array<double, NUMBER_BINS> bins{};
  for (int c = 0; c < CODES; ++c)
    bins[static_cast<size_t>(c * NUMBER_BINS / CODES)] += acc[OFF_HIST_MAX + static_cast<uint32_t>(c)];
  // (the bars of a letterbox do not make everything else small)
  double most = 0.0;
  for (size_t i = 1; i < bins.size(); ++i)
    most = std::max(most, bins[i]);
  std::vector<uint8_t> out(NUMBER_BINS);
  for (size_t i = 0; i < bins.size(); ++i)
    out[i] = bins[i] > 0.0 ? static_cast<uint8_t>(std::max(1.0, std::round(255.0 * Seen(bins[i], most)))) : 0;
  return out;
}

/*!
 * \brief What the picture was made into, measured: for lights of it before it is mapped, the light that they have now,
 *        both in cd/m2
 *
 * A mapping that keeps the order of the lights gives as many samples below a light as below what it became, so each
 * code of one histogram has its place in the other. Only for lights that this picture has.
 */
inline std::vector<std::array<float, 2>> CurveNumbers(const uint32_t* in, const Signal& from, const uint32_t* out, const Signal& to)
{
  constexpr int POINTS = 48;
  const double inAll = in[W_TOTAL], outAll = out[W_TOTAL];
  if (inAll < 1.0 || outAll < 1.0)
    return {};
  std::vector<std::array<float, 2>> curve;
  double inSeen = 0.0, outSeen = 0.0;
  int o = 0, last = -1;
  for (int c = 0; c < CODES; ++c)
  {
    const double here = in[OFF_HIST_MAX + static_cast<uint32_t>(c)];
    if (here <= 0.0)
      continue;
    // (the middle of the samples of this code: its ends are of those beside it)
    const double at = (inSeen + here / 2.0) / inAll;
    inSeen += here;
    while (o < CODES - 1 && (outSeen + out[OFF_HIST_MAX + static_cast<uint32_t>(o)]) / outAll < at)
      outSeen += out[OFF_HIST_MAX + static_cast<uint32_t>(o++)];
    if (last >= 0 && c - last < CODES / POINTS && inSeen < inAll)
      continue;
    last = c;
    curve.push_back({static_cast<float>(NitsOfCode(from, c)), static_cast<float>(NitsOfCode(to, o))});
  }
  return curve;
}

inline std::vector<uint8_t> WaveNumbers(const uint32_t* acc, int planes)
{
  constexpr int across = WAVE_COLUMNS / NUMBER_COLUMNS, up = WAVE_LEVELS / NUMBER_LEVELS;
  const double samples = std::max<double>(acc[W_TOTAL], 1.0) / NUMBER_COLUMNS;
  std::vector<uint8_t> out(static_cast<size_t>(planes) * NUMBER_COLUMNS * NUMBER_LEVELS / 2);
  size_t at = 0;
  for (int p = 0; p < planes; ++p)
    for (int c = 0; c < NUMBER_COLUMNS; ++c)
      for (int l = 0; l < NUMBER_LEVELS; ++l, ++at)
      {
        double sum = 0.0;
        for (int x = 0; x < across; ++x)
          for (int y = 0; y < up; ++y)
            sum += WaveCount(acc, p, c * across + x, l * up + y);
        const int seen = sum > 0.0 ? std::max(1, static_cast<int>(std::lround(15.0 * Seen(sum, samples / 6.0)))) : 0;
        out[at / 2] |= static_cast<uint8_t>(at % 2 ? seen : seen << 4);
      }
  return out;
}

//! What is said of a cell: by ClipNumbers(), and of what is lost by AddLost(), where the film was measured too
enum class Clipped : uint8_t
{
  NO = 0,
  HIGH = 1,
  LOW = 2,
  LOST = 3 //!< the film has detail there that goes out as one light
};
//! Where the picture is at its limit (ForClipped()): two bits a cell, from the top left, the first ones the highest
inline std::vector<uint8_t> ClipNumbers(const uint32_t* acc, const Params& p)
{
  std::vector<uint8_t> out(static_cast<size_t>(CLIP_COLUMNS) * CLIP_ROWS / 4);
  ForClipped(acc, p,
             [&out](int c, int r, bool high)
             {
               const auto at = static_cast<size_t>(r * CLIP_COLUMNS + c);
               out[at / 4] |= static_cast<uint8_t>(static_cast<int>(high ? Clipped::HIGH : Clipped::LOW) << (6 - at % 4 * 2));
             });
  return out;
}

inline std::vector<uint8_t> ChartNumbers(const uint32_t* acc)
{
  constexpr int by = CIE_BINS / NUMBER_CELLS;
  std::vector<double> cells(static_cast<size_t>(NUMBER_CELLS * NUMBER_CELLS));
  double most = 0.0;
  for (int y = 0; y < CIE_BINS; ++y)
    for (int x = 0; x < CIE_BINS; ++x)
    {
      double& cell = cells[static_cast<size_t>(y / by * NUMBER_CELLS + x / by)];
      cell += acc[OFF_CIE + static_cast<uint32_t>(y * CIE_BINS + x)];
      most = std::max(most, cell);
    }
  std::vector<uint8_t> out(cells.size() / 2);
  for (size_t i = 0; i < cells.size(); ++i)
  {
    const int seen = cells[i] > 0.0 ? std::max(1, static_cast<int>(std::lround(15.0 * Seen(cells[i], most / 4.0)))) : 0;
    out[i / 2] |= static_cast<uint8_t>(i % 2 ? seen : seen << 4);
  }
  return out;
}

} // namespace HADES_SCOPES
