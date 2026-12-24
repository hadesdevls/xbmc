/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: a calibration that is a matrix of nine numbers, as a 3D LUT that the display takes (DisplayLut.h).
 *
 * Some instruments and programs give a display's correction as a matrix: each row makes one of the red, green and blue
 * of the output out of the three of the picture, in linear light. A picture goes out in a gamma or in PQ, so that the
 * matrix is written as a .cube of the signal: to linear light, the matrix, and back, at 65 points a side. Between them
 * the LUT is interpolated as any other. Pure logic: a host test runs it (tools/regress of LibreELEC, kodi-host).
 */
namespace KODI::WINDOWING::GBM::DISPLAY_LUT
{

using Matrix = std::array<double, 9>; //!< row by row

//! How the signal and linear light go together
enum class Transfer
{
  GAMMA_24, //!< SDR on a display of BT.1886 with no light in its black
  GAMMA_22,
  PQ, //!< HDR10 (SMPTE ST 2084)
};

constexpr int MATRIX_POINTS = 65;
//! The line by which the .cube says that its values go from 0 to 255, whatever the setting says of the files of other
//! programs (dvbridge_lut.h: DVBRIDGE_LUT_FULL_RANGE)
constexpr std::string_view MATRIX_RANGE = "# LibreELEC Hades: full range";

/*!
 * \brief The matrix that a text has: nine numbers, or the twelve of OpenColorIO's .spimtx whose fourth column (what is
 *        added) is zero, apart with blanks, commas, semicolons or brackets. What comes after a # is left out. none, and
 *        why, where it is anything else
 */
inline std::optional<Matrix> ParseMatrix(std::string_view text, std::string& why)
{
  // (nine numbers and what somebody wrote about them: all the words are kept to be counted)
  constexpr size_t most = 64 * 1024;
  if (text.size() > most)
  {
    why = "a matrix has nine numbers, and this file is far too large for that";
    return std::nullopt;
  }
  std::string clean;
  bool comment = false;
  for (const char c : text)
  {
    comment = c == '\n' || c == '\r' ? false : comment || c == '#';
    clean += comment || c == '[' || c == ']' || c == '(' || c == ')' || c == '{' || c == '}' || c == ';' ? ' ' : c;
  }
  const auto split = [](std::string_view line, std::string_view apart)
  {
    std::vector<std::string_view> out;
    for (size_t at = 0; (at = line.find_first_not_of(apart, at)) != std::string_view::npos;)
    {
      const size_t end = std::min(line.find_first_of(apart, at), line.size());
      out.push_back(line.substr(at, end - at));
      at = end;
    }
    return out;
  };
  // (0,98 0,01 0,01: numbers of a program in a language that writes them so)
  if (const size_t words = split(clean, " \t\r\n").size(); clean.find('.') == std::string::npos && (words == 9 || words == 12))
    std::ranges::replace(clean, ',', '.');
  const auto words = split(clean, " \t\r\n,");
  if (words.size() != 9 && words.size() != 12)
  {
    why = "a matrix has nine numbers, and this has " + std::to_string(words.size()) + " values";
    return std::nullopt;
  }
  Matrix out{};
  const size_t columns = words.size() / 3;
  for (size_t i = 0; i < words.size(); ++i)
  {
    const std::string_view word = words[i].starts_with('+') ? words[i].substr(1) : words[i];
    double value = 0.0;
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
    if (error != std::errc() || end != word.data() + word.size() || !std::isfinite(value) || std::abs(value) > 8.0)
    {
      why = "one of its values is not a number of a matrix";
      return std::nullopt;
    }
    if (i % columns < 3)
      out[i / columns * 3 + i % columns] = value;
    else if (value != 0.0)
    {
      why = "its fourth column adds light, which a display cannot take from black";
      return std::nullopt;
    }
  }
  return out;
}

inline double ToLight(Transfer transfer, double signal)
{
  if (transfer != Transfer::PQ)
    return std::pow(signal, transfer == Transfer::GAMMA_24 ? 2.4 : 2.2);
  const double p = std::pow(signal, 32.0 / 2523.0);
  return std::pow(std::max(p - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - 2392.0 / 128.0 * p), 8192.0 / 1305.0);
}

inline double ToSignal(Transfer transfer, double light)
{
  if (transfer != Transfer::PQ)
    return std::pow(light, 1.0 / (transfer == Transfer::GAMMA_24 ? 2.4 : 2.2));
  const double y = std::pow(light, 1305.0 / 8192.0);
  return std::pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), 2523.0 / 32.0);
}

//! What a signal goes out as, exactly: within [0, 1]
inline std::array<double, 3> ThroughMatrix(const Matrix& matrix, Transfer transfer, const std::array<double, 3>& signal)
{
  std::array<double, 3> light{}, out{};
  for (size_t c = 0; c < 3; ++c)
    light[c] = ToLight(transfer, signal[c]);
  for (size_t c = 0; c < 3; ++c)
    out[c] = ToSignal(transfer, std::clamp(matrix[c * 3] * light[0] + matrix[c * 3 + 1] * light[1] + matrix[c * 3 + 2] * light[2],
                                           0.0, 1.0));
  return out;
}

//! ... as the text of a .cube
inline std::string CubeOf(const Matrix& matrix, Transfer transfer, std::string_view title)
{
  std::string out = "TITLE \"";
  for (const char c : title.substr(0, 100))
    out += c == '"' || static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
  out.append("\"\n").append(MATRIX_RANGE).append("\n# Made of a matrix, in linear light:\n");
  out.reserve(static_cast<size_t>(MATRIX_POINTS) * MATRIX_POINTS * MATRIX_POINTS * 27 + 512);
  std::array<char, 32> number{};
  const auto put = [&out, &number](double value, char after)
  {
    const auto end = std::to_chars(number.data(), number.data() + number.size(), value, std::chars_format::fixed, 6).ptr;
    out.append(number.data(), end);
    out += after;
  };
  for (size_t row = 0; row < 3; ++row)
  {
    out += "# ";
    for (size_t c = 0; c < 3; ++c)
      put(matrix[row * 3 + c], c < 2 ? ' ' : '\n');
  }
  out += "LUT_3D_SIZE " + std::to_string(MATRIX_POINTS) + '\n';
  constexpr double last = MATRIX_POINTS - 1;
  for (int b = 0; b < MATRIX_POINTS; ++b)
    for (int g = 0; g < MATRIX_POINTS; ++g)
      for (int r = 0; r < MATRIX_POINTS; ++r)
      {
        const auto rgb = ThroughMatrix(matrix, transfer, {r / last, g / last, b / last});
        put(rgb[0], ' ');
        put(rgb[1], ' ');
        put(rgb[2], '\n');
      }
  return out;
}

} // namespace KODI::WINDOWING::GBM::DISPLAY_LUT
