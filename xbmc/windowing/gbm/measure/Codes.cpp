/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Codes.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>

#include <fcntl.h>
#include <lzma.h>
#include <sys/stat.h>
#include <unistd.h>

namespace KODI::WINDOWING::GBM::MEASURE::CODES
{
namespace
{

constexpr size_t MOST_OPENED = 64 * 1024 * 1024; //!< bytes of the archive once it is opened
constexpr uint64_t MOST_MEMORY = 128 * 1024 * 1024; //!< ... and to open it

//! What is inside; empty: it is not whole, or it is more than it should be
std::string Opened(std::string_view archive)
{
  lzma_stream stream = LZMA_STREAM_INIT;
  if (lzma_stream_decoder(&stream, MOST_MEMORY, LZMA_TELL_UNSUPPORTED_CHECK) != LZMA_OK)
    return {};
  std::string out(MOST_OPENED, '\0');
  stream.next_in = reinterpret_cast<const uint8_t*>(archive.data());
  stream.avail_in = archive.size();
  stream.next_out = reinterpret_cast<uint8_t*>(out.data());
  stream.avail_out = out.size();
  const lzma_ret end = lzma_code(&stream, LZMA_FINISH);
  out.resize(end == LZMA_STREAM_END ? stream.total_out : 0);
  lzma_end(&stream);
  return out;
}

//! A file of a tar, by the end of its name
std::string_view Member(std::string_view tar, std::string_view wanted)
{
  constexpr size_t BLOCK = 512;
  while (tar.size() >= BLOCK && tar[0] != '\0')
  {
    const std::string_view name = tar.substr(0, std::min<size_t>(100, tar.find('\0')));
    size_t size = 0;
    for (const char c : tar.substr(124, 11))
    {
      if (c < '0' || c > '7')
        return {};
      size = size * 8 + static_cast<size_t>(c - '0');
    }
    const bool file = tar[156] == '0' || tar[156] == '\0';
    tar.remove_prefix(BLOCK);
    if (size > tar.size())
      return {};
    if (file && name.ends_with(wanted))
      return tar.substr(0, size);
    tar.remove_prefix(std::min((size + BLOCK - 1) / BLOCK * BLOCK, tar.size()));
  }
  return {};
}

//! Reads a line of C, piece by piece; once something is not what it has to be, nothing is
class CLine
{
public:
  explicit CLine(std::string_view text) : m_text(text) {}

  bool Is(std::string_view piece)
  {
    Spaces();
    if (!m_good || !m_text.starts_with(piece))
      return false;
    m_text.remove_prefix(piece.size());
    return true;
  }
  void Has(std::string_view piece) { m_good = Is(piece) && m_good; }
  //! what follows, as far as it is of these letters
  template<typename GOOD>
  std::string_view Word(size_t most, GOOD good)
  {
    Spaces();
    const auto end = std::ranges::find_if_not(m_text, good);
    const std::string_view word = m_text.substr(0, static_cast<size_t>(end - m_text.begin()));
    m_good = m_good && !word.empty() && word.size() <= most;
    m_text.remove_prefix(word.size());
    return word;
  }
  bool Ends()
  {
    Spaces();
    return m_good && m_text.empty();
  }
  bool Good() const { return m_good; }

private:
  void Spaces()
  {
    m_text.remove_prefix(std::min(m_text.find_first_not_of(" \t"), m_text.size()));
  }

  std::string_view m_text;
  bool m_good = true;
};

bool IsHex(char c)
{
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

bool IsKind(char c)
{
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

std::string Half(CLine& line)
{
  line.Has("0x");
  std::string half(line.Word(8, [](char c) { return IsHex(c) || (c >= 'A' && c <= 'F'); }));
  for (char& c : half)
    if (c >= 'A' && c <= 'F')
      c = static_cast<char>(c - 'A' + 'a');
  return half.size() > 8 ? half : std::string(8 - half.size(), '0') + half;
}

//! i1d3_WORD
std::string Kind(CLine& line)
{
  const std::string_view word = line.Word(20, IsKind);
  if (!word.starts_with("i1d3_"))
    line.Has("i1d3_");
  return std::string(word.substr(std::min<size_t>(5, word.size())));
}

} // namespace

std::string FromSource(std::string_view source)
{
  constexpr std::string_view HEAD = "} i1d3_codes[] = {\n";
  const size_t head = source.find(HEAD);
  if (head == std::string_view::npos || source.find(HEAD, head + 1) != std::string_view::npos)
    return {};
  source.remove_prefix(head + HEAD.size());

  std::string codes;
  while (true)
  {
    const size_t end = source.find('\n');
    if (end == std::string_view::npos)
      return {};
    CLine line(source.substr(0, end));
    source.remove_prefix(end + 1);
    if (line.Is("/*"))
      continue; // (a comment of a line)
    line.Has("{");
    if (line.Is("NULL"))
      break; // the free places, and its end: there are no more after them
    line.Has("\"");
    line.Word(31, [](char c) { return c >= ' ' && c <= '~' && c != '"'; });
    line.Has("\"");
    line.Has(",");
    line.Has("{");
    const std::string first = Half(line);
    line.Has(",");
    const std::string second = Half(line);
    line.Has("}");
    line.Has(",");
    const std::string base = Kind(line);
    line.Has(",");
    const std::string maker = Kind(line);
    line.Has("}");
    line.Has(",");
    if (!line.Ends())
      return {};
    codes += base + ' ' + maker + ' ' + first + ' ' + second + '\n';
  }
  return AreCodes(codes) ? codes : std::string{};
}

std::string FromArchive(std::string_view archive)
{
  const std::string tar = Opened(archive);
  return FromSource(Member(tar, "/spectro/i1d3.c"));
}

bool AreCodes(std::string_view text)
{
  if (text.empty() || text.size() > MOST_BYTES || text.back() != '\n')
    return false;
  size_t count = 0;
  while (!text.empty())
  {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text.remove_prefix(end + 1);
    if (line.ends_with(' '))
      return false;
    std::array<std::string_view, 4> words;
    for (std::string_view& word : words)
    {
      const size_t space = line.find(' ');
      word = line.substr(0, space);
      line.remove_prefix(space == std::string_view::npos ? line.size() : space + 1);
    }
    if (++count > MOST || !line.empty() || words[0].empty() || words[0].size() > 15 ||
        words[1].empty() || words[1].size() > 15 || !std::ranges::all_of(words[0], IsKind) ||
        !std::ranges::all_of(words[1], IsKind) || words[2].size() != 8 || words[3].size() != 8 ||
        !std::ranges::all_of(words[2], IsHex) || !std::ranges::all_of(words[3], IsHex))
      return false;
  }
  return true;
}

std::string Load(const std::string& path)
{
  const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (file < 0)
    return {};
  std::string text(MOST_BYTES + 1, '\0');
  const ssize_t size = read(file, text.data(), text.size());
  close(file);
  text.resize(size > 0 ? static_cast<size_t>(size) : 0);
  return AreCodes(text) ? text : std::string{};
}

bool Save(const std::string& path, std::string_view codes)
{
  if (!AreCodes(codes))
    return false;
  // (all of it or nothing, whatever happens; and only for the user that Kodi runs as)
  const std::string part = path + ".part";
  unlink(part.c_str());
  const int file = open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (file < 0)
    return false;
  bool good = write(file, codes.data(), codes.size()) == static_cast<ssize_t>(codes.size()) &&
              fsync(file) == 0;
  good = close(file) == 0 && good && rename(part.c_str(), path.c_str()) == 0;
  if (!good)
    unlink(part.c_str());
  return good;
}

bool Forget(const std::string& path)
{
  return unlink(path.c_str()) == 0 || errno == ENOENT;
}

} // namespace KODI::WINDOWING::GBM::MEASURE::CODES
