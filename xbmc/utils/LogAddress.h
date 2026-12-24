/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>

/*!
 * \brief The addresses that Kodi's log writes, without what opens them
 *
 * A link of a file host or of a storage service opens its file to anybody who has it: what makes it
 * secret is a key in its path, often its last part, or in its query. A log stays on the system, and
 * it is what a person shares to get help. CURL::GetRedacted() takes only a user and a password out,
 * and most of what writes an address, add-ons and FFmpeg among them, doesn't even ask it.
 *
 * TextForLog() is for a whole line, and CLog takes every one through it. In each address of it the
 * server, the names of the files and of the arguments stay, and what isn't made of words is left
 * out. So is the value of an argument whose name says that it is a secret, whatever it looks like.
 */
namespace KODI::UTILS::LOG_PRIVACY
{
//! What the log writes for a part of an address that is a key, or that may be one
constexpr std::string_view NO_NAME = "***";

namespace DETAIL
{
// the same in every locale
constexpr char Lower(char c)
{
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}
constexpr bool IsDigit(char c)
{
  return c >= '0' && c <= '9';
}
constexpr bool IsUpper(char c)
{
  return c >= 'A' && c <= 'Z';
}
constexpr bool IsAscii(char c)
{
  return static_cast<unsigned char>(c) < 0x80;
}
constexpr bool IsAlnum(char c)
{
  return IsDigit(c) || (Lower(c) >= 'a' && Lower(c) <= 'z') || !IsAscii(c);
}
constexpr int Hex(char c)
{
  return IsDigit(c) ? c - '0' : Lower(c) >= 'a' && Lower(c) <= 'f' ? Lower(c) - 'a' + 10 : -1;
}
constexpr bool IsOneOf(char c, std::string_view list)
{
  return list.find(c) != std::string_view::npos;
}

inline std::string ToLower(std::string_view text)
{
  std::string lower(text);
  std::ranges::transform(lower, lower.begin(), Lower);
  return lower;
}

//! \param at a '%'
inline bool IsEscape(std::string_view text, std::size_t at)
{
  return at + 2 < text.size() && text[at] == '%' && Hex(text[at + 1]) >= 0 &&
         Hex(text[at + 2]) >= 0;
}

inline std::string Decode(std::string_view text)
{
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i)
  {
    if (IsEscape(text, i))
    {
      out += static_cast<char>(Hex(text[i + 1]) * 16 + Hex(text[i + 2]));
      i += 2;
    }
    else
      out += text[i];
  }
  return out;
}

//! As CURL::Encode() does it, with what the log writes for a key as it is
inline std::string Encode(std::string_view text)
{
  constexpr std::string_view DIGITS = "0123456789abcdef";
  std::string out;
  for (const char c : text)
  {
    if ((IsAlnum(c) && IsAscii(c)) || IsOneOf(c, "-_.!()*"))
      out += c;
    else
    {
      const auto byte = static_cast<unsigned char>(c);
      out += {'%', DIGITS[byte >> 4], DIGITS[byte & 15]};
    }
  }
  return out;
}

//! "S01E02", "s2024e10e11"
inline bool IsEpisode(std::string_view word)
{
  bool first = true;
  for (std::size_t i = 0; i < word.size(); first = false)
  {
    if (Lower(word[i++]) != (first ? 's' : 'e'))
      return false;
    const std::size_t start = i;
    while (i < word.size() && IsDigit(word[i]))
      ++i;
    if (i == start || i - start > 4)
      return false;
  }
  return !first;
}

/*!
 * \brief Whether letters are a word or some together ("BluRay", "LibreELEC"), not random ones
 *
 * A word has vowels, not many consonants in a row and few of its rarest letters, and begins with
 * its capital if it has one. Up to four letters may be initials.
 */
inline bool IsSpoken(std::string_view letters)
{
  std::size_t capitals = 0;
  std::size_t vowels = 0;
  std::size_t rare = 0;
  std::size_t consonants = 0; // in a row, and the most of them
  std::size_t most = 0;
  std::size_t humps = 0; // a capital after a small letter
  std::size_t odd = 0; // a small letter alone between capitals, or after some and the last one
  for (std::size_t i = 0; i < letters.size(); ++i)
  {
    const char c = Lower(letters[i]);
    const char next = i + 1 < letters.size() ? letters[i + 1] : '\0';
    const bool isVowel = IsOneOf(c, "aeiouy");
    vowels += isVowel;
    consonants = isVowel ? 0 : consonants + 1;
    most = std::max(most, consonants);
    rare += (IsOneOf(c, "jxz") && Lower(next) != c) || (c == 'q' && Lower(next) != 'u');
    if (IsUpper(letters[i]))
    {
      ++capitals;
      humps += i > 0 && !IsUpper(letters[i - 1]);
    }
    else
      odd += i > 0 && IsUpper(letters[i - 1]) &&
             (IsUpper(next) || (next == '\0' && i > 1 && IsUpper(letters[i - 2])));
  }
  const bool sameCase = capitals == 0 || capitals == letters.size();
  if (letters.size() <= 4)
    return sameCase || vowels > 0;
  return vowels * 7 >= letters.size() && most <= 4 &&
         rare <= std::max<std::size_t>(1, letters.size() / 8) &&
         (sameCase || (humps * 4 <= std::max<std::size_t>(letters.size(), 8) &&
                       odd <= letters.size() / 12));
}

//! Words of addresses whose letters don't follow each other as in other words
inline bool IsWordOfAddresses(std::string_view word)
{
  constexpr std::string_view KNOWN[] = {
      "bookmarks", "dashboard", "dolbyvision", "downloads", "github",    "graphql",    "hdr10",
      "hdr10plus", "imdb",      "jsonrpc",     "netflix",   "nexus",     "thumbnail",  "thumbnails",
      "tmdb",      "truehd",    "tvdb",        "tvshow",    "tvshows",   "uhdbluray",  "webdav",
      "webdl",     "xmltv"};
  return std::ranges::find(KNOWN, std::string_view(ToLower(word))) != std::end(KNOWN);
}

/*!
 * \brief Whether letters and digits without anything between them are a word, a number or what the
 * names of films have (1080p, x265, HDR10Plus, S01E02, tt0111161), and not a piece of a key
 */
inline bool IsWord(std::string_view word)
{
  if (!std::ranges::all_of(word, IsAscii))
    return true;
  if (word.size() > 40)
    return false;
  if (IsEpisode(word) || IsWordOfAddresses(word))
    return true;

  std::string_view letters[3];
  std::size_t numbers[3]{};
  std::size_t groups = 0; // of letters or of digits
  std::size_t digits = 0;
  for (std::size_t i = 0; i < word.size(); ++groups)
  {
    if (groups == 3)
      return false;
    const bool isNumber = IsDigit(word[i]);
    const std::size_t start = i;
    while (i < word.size() && IsDigit(word[i]) == isNumber)
      ++i;
    if (isNumber)
      digits += numbers[groups] = i - start;
    else if (letters[groups] = word.substr(start, i - start); !IsSpoken(letters[groups]))
      return false;
  }
  if (digits == word.size()) // a date, a time in milliseconds
    return digits <= 13;
  if (digits == 0)
    return word.size() < 13 || !std::ranges::all_of(word, IsUpper);
  // "tt0111161", "movie2024", "1080p"
  if (groups == 2)
    return digits <= 4 || (word.size() - digits <= 3 && digits <= 10);
  // "1920x1080", "1x02", "5p1"
  if (letters[1].size() == 1)
    return digits <= 8;
  // "HDR10Plus", "BluRay1080p", "Top100Songs"
  return word.size() <= 12 && numbers[1] >= 2 && numbers[1] <= 4;
}
} // namespace DETAIL

namespace DETAIL
{
/*!
 * How often a letter follows another one in words and in the names of files and folders, the first
 * letter a row and the second one a column: 5 is as often as if any could follow, each step up
 * twice that and each step down half (tools/regress/kodi-host/netprivacy/letterpairs.py of LibreELEC
 * Hades makes it, from texts in fourteen languages and the names of two source trees)
 */
constexpr std::string_view PAIRS[] = {
    "34664261413667050657541051", // a
    "73436331631652630655732432", // b
    "62436217516531730547420032", // c
    "63268231711532630543451211", // d
    "54654542412557542876343431", // e
    "73126620800440800554400030", // f
    "64437144521634350663830020", // g
    "80258200620222620536413020", // h
    "65665440313657640566243302", // i
    "70048210403216832060520002", // j
    "74348434625443740465523020", // k
    "74347232702632730066520030", // l
    "75538230601442660243613030", // m
    "62576672513345550367441031", // n
    "44562361423657450765555220", // o
    "61447334600723660745661030", // p
    "00440000400530050345901000", // q
    "73558342603453740466443052", // r
    "52637225614432551268512241", // s
    "72447334711442640656543141", // t
    "55455440722656250767220401", // u
    "63368321802022630633210000", // v
    "71347324801344650562031040", // w
    "57546433504260250458230340", // x
    "56547444432656461575334220", // y
    "72318010700034630203505064", // z
};

//! How closely letters have to follow each other as in words, in tenths of the scale of PAIRS. Of a
//! hundred names of the files of Kodi, each takes about one for letters at random; of a hundred words
//! of seven letters at random, the first takes thirteen for a word, and the second seven
constexpr std::size_t READS = 46;
constexpr std::size_t READS_WELL = 50;

//! Whether letters follow each other as in a word. Three or less may be initials.
inline bool Reads(std::string_view letters, std::size_t limit)
{
  if (letters.size() <= 3)
    return true;
  std::size_t sum = 0;
  for (std::size_t i = 1; i < letters.size(); ++i)
    sum += PAIRS[Lower(letters[i - 1]) - 'a'][Lower(letters[i]) - 'a'] - '0';
  return sum * 10 >= limit * (letters.size() - 1);
}

//! ... or each of some words together, begun with a capital ("VideoPlayer", "TVShows", "iPlayer")
inline bool AllRead(std::string_view letters, std::size_t limit)
{
  const std::size_t capitals = std::ranges::count_if(letters, IsUpper);
  if (capitals == 0 || capitals == letters.size() || (capitals == 1 && IsUpper(letters[0])))
    return Reads(letters, limit);
  std::size_t start = 0;
  for (std::size_t i = 1; i <= letters.size(); ++i)
  {
    if (i < letters.size() && !(IsUpper(letters[i]) && !IsUpper(letters[i - 1])))
      continue;
    const std::string_view word = letters.substr(start, i - start);
    if (word.size() < (start == 0 ? 1U : 3U) || !Reads(word, limit))
      return false;
    start = i;
  }
  return true;
}

//! What a part of a path is among the others, for ShortKey()
enum class Place
{
  AMONG_NAMES,
  WHERE_KEYS_ARE, //!< after "/d/", "/file/"... or the whole path, as in the short links
};

//! Whether what comes after this part of a path is usually the key of a file
inline bool LeadsToAKey(std::string_view part)
{
  constexpr std::string_view ROUTES[] = {"d",    "dl",    "download", "e",      "embed", "f",
                                         "file", "files", "folder",   "get",    "link",  "s",
                                         "sh",   "share", "stream",   "u",      "v",     "x"};
  return std::ranges::find(ROUTES, std::string_view(ToLower(part))) != std::end(ROUTES);
}

/*!
 * \brief Whether a part of the path of a server is one of the short keys that IsWord() takes for a
 *        word ("aB3dX9k", "k7qzt2")
 *
 * Only a part without an extension, in one or two pieces joined by '-' or '_': the name of a file
 * says what the address is of. Where the key of a file is expected, digits among letters are one;
 * elsewhere they may be the name of a folder or of a version ("x265", "w500", "2160p"). A key made of
 * nothing but digits is not told from the number of a page.
 */
inline bool ShortKey(std::string_view part, Place place)
{
  if (part.size() < 5 || part.size() > 24 || std::ranges::all_of(part, IsDigit) ||
      !std::ranges::all_of(part, [](char c) { return IsAscii(c) && (IsAlnum(c) || c == '-' || c == '_'); }))
    return false;
  if (std::ranges::count_if(part, [](char c) { return !IsAlnum(c); }) > 2)
    return false;

  const bool open = place == Place::WHERE_KEYS_ARE;
  const std::size_t limit = open ? READS_WELL : READS;
  std::size_t read = 0;
  std::size_t others = 0;
  for (std::size_t i = 0; i < part.size();)
  {
    std::size_t end = i;
    while (end < part.size() && IsAlnum(part[end]))
      ++end;
    const std::string_view piece = part.substr(i, end - i);
    i = end + 1;

    // letters, digits and letters, in this order, any of them empty
    std::size_t first = 0;
    while (first < piece.size() && !IsDigit(piece[first]))
      ++first;
    std::size_t last = first;
    while (last < piece.size() && IsDigit(piece[last]))
      ++last;
    const std::string_view head = piece.substr(0, first);
    const std::string_view tail = piece.substr(last);
    const std::size_t digits = last - first;

    bool reads = false;
    if (digits == 0)
      reads = AllRead(head, limit) || IsWordOfAddresses(head);
    else if (IsEpisode(piece) || IsWordOfAddresses(piece) || (head.empty() && tail.empty()))
      reads = true;
    else if (tail.empty())
      // "x265", "w1280", "season2", "segment00012", and in any place the number of a film in IMDb
      reads = (digits >= 7 && ToLower(head) == "tt") ||
              (!open && (digits <= 4 || (digits <= 6 && piece[first] == '0')) && AllRead(head, limit));
    else if (head.empty())
      // "2160p", "60fps", "1920x1080", "1080p60"
      reads = (digits >= 3 && IsOneOf(Lower(tail[0]), "ipx") &&
               std::ranges::all_of(tail.substr(1), IsDigit)) ||
              (!open && digits <= 2 && tail.size() <= 4 && std::ranges::none_of(tail, IsDigit));
    else
      // "v1beta"
      reads = !open && Lower(piece[0]) == 'v' && first == 1 && digits <= 2 && tail.size() >= 4 &&
              std::ranges::none_of(tail, IsDigit) && Reads(tail, limit);
    (reads ? read : others) += piece.size();
  }
  return others > 0 && others >= read;
}

//! Whether a server is on the network of the house, or this system: its paths are names of folders
inline bool IsNearby(std::string_view host)
{
  std::string name = ToLower(host);
  if (name.starts_with('['))
  {
    name = name.substr(1, name.find(']') - 1);
    return name == "::1" || name.starts_with("fe8") || name.starts_with("fc") || name.starts_with("fd");
  }
  name = name.substr(0, name.find(':'));
  constexpr std::string_view ENDS[] = {".lan", ".local", ".home", ".home.arpa", ".internal", ".localdomain"};
  if (name.find('.') == std::string::npos ||
      std::ranges::any_of(ENDS, [&name](std::string_view end) { return name.ends_with(end); }))
    return true;
  if (!std::ranges::all_of(name, [](char c) { return IsDigit(c) || c == '.'; }))
    return false;
  // 10/8, 127/8, 192.168/16, 169.254/16, 172.16/12
  if (name.starts_with("10.") || name.starts_with("127.") || name.starts_with("192.168.") ||
      name.starts_with("169.254."))
    return true;
  return name.starts_with("172.") && name.size() > 6 && name[6] == '.' &&
         ((name[4] == '1' && name[5] >= '6') || name[4] == '2' || (name[4] == '3' && name[5] <= '1'));
}
} // namespace DETAIL

/*!
 * \brief The last part of a path, or the value of an argument, as the log writes it
 *
 * A name is written: it tells what an address is of. A key isn't: the links of a file host, of an
 * account or signed for a while end in one, or have it in the name of the file. What isn't made of
 * words is taken as a key. In a name, only the pieces that aren't words are left out (a checksum of
 * eight digits stays), and the extension is always written.
 */
inline std::string NameForLog(std::string_view name)
{
  using namespace DETAIL;

  std::string_view extension;
  if (const std::size_t dot = name.rfind('.');
      dot != std::string_view::npos && name.size() - dot >= 3 && name.size() - dot <= 6 &&
      std::ranges::all_of(name.substr(dot + 1), [](char c) { return IsAlnum(c) && IsAscii(c); }) &&
      !std::ranges::all_of(name.substr(dot + 1), IsDigit))
    extension = name.substr(dot);
  const std::string_view stem = name.substr(0, name.size() - extension.size());

  std::string out;
  std::size_t words = 0;
  std::size_t others = 0;
  for (std::size_t i = 0; i < stem.size();)
  {
    if (IsEscape(stem, i))
    {
      out += stem.substr(i, 3);
      i += 3;
      continue;
    }
    if (!IsAlnum(stem[i]))
    {
      out += stem[i++];
      continue;
    }
    std::size_t end = i;
    while (end < stem.size() && IsAlnum(stem[end]))
      ++end;
    const std::string_view word = stem.substr(i, end - i);
    const bool isWord = IsWord(word);
    if (!isWord)
      others += word.size();
    else if (word.size() > 2)
      words += word.size();
    const bool letters = std::ranges::none_of(word, IsDigit);
    out += isWord || word.size() <= 8 || (letters && word.size() <= 14) ? word : NO_NAME;
    i = end;
  }
  // The name of a file is allowed more of them than one that isn't of a file
  if (extension.empty() ? others > 3 && others >= words : others > 5 && others >= 2 * words)
    out = NO_NAME;
  return out.append(extension);
}

namespace DETAIL
{
//! Whether the name of an argument says that its value opens something, or who someone is
inline bool NamesASecret(std::string_view name)
{
  constexpr std::string_view ANYWHERE[] = {"apikey",     "authkey", "authoriz", "cookie",
                                           "credent",    "oauth",   "passw",    "passphrase",
                                           "secret",     "session", "signature", "token"};
  constexpr std::string_view WORDS[] = {
      "account", "auth", "client", "code",   "email", "hash", "hmac",   "jwt",  "key",
      "keys",    "login", "mail",  "md5",    "pass",  "pin",  "policy", "pwd",  "sid",
      "sig",     "sign", "ticket", "user",   "userid", "username", "usr", "uuid"};

  const std::string lower = ToLower(name);
  if (std::ranges::any_of(ANYWHERE, [&lower](std::string_view part)
                          { return lower.find(part) != std::string::npos; }))
    return true;

  // a word of it: "api_key", "X-Amz-Credential", "accessKey"
  for (std::size_t i = 0; i < name.size();)
  {
    std::size_t end = i + 1;
    while (end < name.size() && IsAlnum(name[end]) == IsAlnum(name[i]) &&
           !(IsUpper(name[end]) && !IsUpper(name[end - 1])))
      ++end;
    if (std::ranges::find(WORDS, std::string_view(lower).substr(i, end - i)) != std::end(WORDS))
      return true;
    i = end;
  }
  return false;
}

//! "://" as it is written inside another address
inline std::size_t FindEncoded(std::string_view text, std::size_t from = 0)
{
  for (std::size_t at = text.find('%', from); at != std::string_view::npos;
       at = text.find('%', at + 1))
  {
    if (std::ranges::equal(text.substr(at, 9), std::string_view("%3a%2f%2f"), {}, Lower))
      return at;
  }
  return std::string_view::npos;
}

//! \param end where a scheme ends. \return where it starts, end if there is none
inline std::size_t SchemeStart(std::string_view text, std::size_t end)
{
  std::size_t start = end;
  while (start > 0 && IsAscii(text[start - 1]) &&
         (IsAlnum(text[start - 1]) || IsOneOf(text[start - 1], "+-.")))
    --start;
  return start;
}
} // namespace DETAIL

inline std::string AddressForLog(std::string_view address, int depth = 0);
inline std::string TextForLog(std::string_view text, int depth = 0);

namespace DETAIL
{
//! What is in another address, which may be one itself
inline std::string ValueInAddress(std::string_view value, int depth)
{
  if (value.find("://") != std::string_view::npos)
    return TextForLog(value, depth + 1);
  if (FindEncoded(value) == std::string_view::npos)
    return NameForLog(value);
  const std::string decoded = Decode(value);
  const std::size_t end = decoded.find("://");
  return Encode(end != std::string::npos && SchemeStart(decoded, end) == 0
                    ? AddressForLog(decoded, depth + 1)
                    : TextForLog(decoded, depth + 1));
}

//! "name=value&name=value", with the values that tell nothing about who asks
inline std::string ArgumentsForLog(std::string_view arguments, int depth)
{
  std::string out;
  while (!arguments.empty())
  {
    const std::size_t end = arguments.find_first_of("&;");
    const std::string_view argument = arguments.substr(0, end);
    const std::size_t equals = argument.find('=');
    if (equals == std::string_view::npos)
      out += ValueInAddress(argument, depth);
    else
    {
      const std::string_view name = argument.substr(0, equals);
      const std::string_view value = argument.substr(equals + 1);
      out.append(name).append("=");
      if (!value.empty())
        out += NamesASecret(name) ? std::string(NO_NAME) : ValueInAddress(value, depth);
    }
    if (end == std::string_view::npos)
      break;
    out += arguments[end];
    arguments.remove_prefix(end + 1);
  }
  return out;
}

//! What an address has after its '|', an option of Kodi or a header, if the log may have its value
inline bool IsKnownOption(std::string_view name)
{
  constexpr std::string_view KNOWN[] = {
      "accept",         "accept-encoding",    "accept-language", "acceptencoding", "auth",
      "connection",     "connection-timeout", "customrequest",   "failonerror",    "noshout",
      "origin",         "range",              "redirect-limit",  "seekable",       "sslcipherlist",
      "user-agent",     "verifypeer"};
  const std::string lower = ToLower(name);
  return std::ranges::find(KNOWN, std::string_view(lower)) != std::end(KNOWN);
}

//! What is between two addresses: the rest of one that has a space
inline std::string OutsideForLog(std::string_view text)
{
  std::string out;
  std::size_t from = 0;
  for (std::size_t at = text.find('='); at != std::string_view::npos; at = text.find('=', at + 1))
  {
    std::size_t start = at;
    while (start > from && (IsAlnum(text[start - 1]) || IsOneOf(text[start - 1], "-_.[]%")))
      --start;
    if (start == at || start == from || !IsOneOf(text[start - 1], "?&|#") ||
        !NamesASecret(text.substr(start, at - start)) ||
        IsKnownOption(text.substr(start, at - start)))
      continue;
    const std::size_t end = std::min(text.find_first_of("&|\"'<> \t\r\n", at), text.size());
    out.append(text.substr(from, at + 1 - from)).append(NO_NAME);
    from = end;
    at = end - 1;
  }
  return out.append(text.substr(from));
}

inline std::string Replace(std::string_view text, std::string_view what, std::string_view with)
{
  std::string out;
  for (std::size_t at = text.find(what); at != std::string_view::npos; at = text.find(what))
  {
    out.append(text.substr(0, at)).append(with);
    text.remove_prefix(at + what.size());
  }
  return out.append(text);
}
} // namespace DETAIL

/*!
 * \brief A path of a server as the log writes it: each of its parts as NameForLog() writes it
 * \param outside the server is not on the network of the house: the short keys of its links are left
 *        out too (DETAIL::ShortKey()), which among the folders of a disk would be their names
 */
inline std::string PathForLog(std::string_view path, int depth = 0, bool outside = true)
{
  using DETAIL::Place;

  // "https://proxy/https://server/file"
  if (const std::size_t end = path.find("://"); end != std::string_view::npos)
  {
    const std::size_t start = DETAIL::SchemeStart(path, end);
    return PathForLog(path.substr(0, start), depth, outside) +
           AddressForLog(path.substr(start), depth + 1);
  }

  // a link that is only its key
  Place place = path.find('/', 1) == std::string_view::npos ? Place::WHERE_KEYS_ARE
                                                            : Place::AMONG_NAMES;
  std::string out;
  while (!path.empty())
  {
    const std::size_t end = path.find('/');
    const std::string_view part = path.substr(0, end);
    if (outside && DETAIL::ShortKey(part, place))
      out += NO_NAME;
    else
      out += DETAIL::ValueInAddress(part, depth);
    if (end == std::string_view::npos)
      break;
    if (!part.empty())
      place = DETAIL::LeadsToAKey(part) ? Place::WHERE_KEYS_ARE : Place::AMONG_NAMES;
    out += '/';
    path.remove_prefix(end + 1);
  }
  return out;
}

//! ... and only the last part of it, which names the file, or is the key of a link
inline std::string LastPartForLog(std::string_view path, std::string_view host)
{
  const std::string all = PathForLog(path, 0, !DETAIL::IsNearby(host));
  return all.substr(all.rfind('/') + 1);
}

//! The server of an address as the log writes it: itself, or the address that it is made of
inline std::string HostForLog(std::string_view host, int depth = 0)
{
  return DETAIL::FindEncoded(host) == std::string_view::npos ? std::string(host)
                                                             : DETAIL::ValueInAddress(host, depth);
}

/*!
 * \brief One address as the log writes it
 *
 * The user and the password are written as CURL::GetRedacted() does it. The path and the query of a
 * file system (smb://, special://...) are the names of files, and are written as they are.
 */
inline std::string AddressForLog(std::string_view address, int depth)
{
  using namespace DETAIL;
  constexpr std::string_view SERVERS[] = {"http",  "https", "shout", "ftp",   "ftps",  "dav",
                                          "davs",  "rtsp",  "rtsps", "rtmp",  "rtmps", "rtmpe",
                                          "rtmpt", "mms",   "mmsh",  "ws",    "wss",   "hls",
                                          "srt",   "plugin", "script"};

  const std::size_t schemeEnd = address.find("://");
  if (schemeEnd == std::string_view::npos)
    return std::string(address);
  if (depth > 8)
    return std::string(NO_NAME);

  const std::string scheme = ToLower(address.substr(0, schemeEnd));
  std::string out(address.substr(0, schemeEnd + 3));
  std::string_view rest = address.substr(schemeEnd + 3);
  if (scheme == "stack")
    return out + TextForLog(rest, depth + 1);

  // the options of Kodi and the headers that it sends
  const std::size_t bar = rest.find('|');
  std::string_view options =
      bar == std::string_view::npos ? std::string_view{} : rest.substr(bar + 1);
  rest = rest.substr(0, bar);

  std::string_view server = rest.substr(0, rest.find('/'));
  if (const std::size_t at = server.rfind('@'); at != std::string_view::npos && scheme != "image")
  {
    const std::string_view user = server.substr(0, at);
    out += user.find(':') == std::string_view::npos ? "USERNAME@" : "USERNAME:PASSWORD@";
    rest.remove_prefix(at + 1);
    server.remove_prefix(at + 1);
  }
  server = server.substr(0, server.find_first_of("?#"));
  out += HostForLog(server, depth);
  rest.remove_prefix(server.size());

  if (std::ranges::find(SERVERS, std::string_view(scheme)) != std::end(SERVERS))
  {
    const std::size_t query = rest.find_first_of("?#");
    // (the path of an add-on has the names that the add-on gave its own pages)
    const bool outside = scheme != "plugin" && scheme != "script" && !IsNearby(server);
    out += PathForLog(rest.substr(0, query), depth, outside);
    if (query != std::string_view::npos)
    {
      out += rest[query];
      out += ArgumentsForLog(rest.substr(query + 1), depth);
    }
  }
  else if (rest.find("://") != std::string_view::npos ||
           FindEncoded(rest) != std::string_view::npos)
    out += TextForLog(rest, depth + 1);
  else
    out += rest;

  for (char before = '|'; bar != std::string_view::npos; before = '&')
  {
    const std::string_view option = options.substr(0, options.find('&'));
    const std::string_view name = option.substr(0, option.find('='));
    (out += before) += name;
    if (name.size() < option.size())
      out.append("=").append(IsKnownOption(name) ? option.substr(name.size() + 1) : NO_NAME);
    if (option.size() == options.size())
      break;
    options.remove_prefix(option.size() + 1);
  }
  return out;
}

/*!
 * \brief A line of the log, with each address in it as AddressForLog() writes it
 *
 * Also one inside a text of JSON, and one that an address has as its server or as an argument, with
 * its "://" encoded. An address ends at a space or a quote, so the arguments with the name of a
 * secret are looked for outside of them as well.
 */
inline std::string TextForLog(std::string_view text, int depth)
{
  using namespace DETAIL;
  constexpr std::string_view ESCAPED = ":\\/\\/"; // JSON may write a slash so
  constexpr std::size_t NONE = std::string_view::npos;

  if (depth > 8)
    return std::string(NO_NAME);

  std::string out;
  std::size_t from = 0;
  std::size_t plain = text.find("://");
  std::size_t encoded = FindEncoded(text);
  std::size_t escaped = text.find(ESCAPED);
  while (plain != NONE || encoded != NONE || escaped != NONE)
  {
    const std::size_t at = std::min({plain, encoded, escaped});
    const std::size_t start = std::max(from, SchemeStart(text, at));
    const bool quoted = start > 0 && text[start - 1] == '\'';
    std::size_t end = at + 3;
    while (end < text.size() && static_cast<unsigned char>(text[end]) > ' ' &&
           !IsOneOf(text[end], "\"<>`") && !(quoted && text[end] == '\'') &&
           !(text[end] == '\\' && (at != escaped || text.substr(end, 2) != "\\/")) &&
           !(at == encoded && text[end] == '&'))
      end += at == escaped && text[end] == '\\' ? 2 : 1;
    end = std::min(end, text.size());

    out += OutsideForLog(text.substr(from, start - from));
    const std::string_view address = text.substr(start, end - start);
    if (start == at)
      out += address;
    else if (at == plain)
      out += AddressForLog(address, depth);
    else if (at == encoded)
      out += ValueInAddress(address, depth);
    else
      out += Replace(AddressForLog(Replace(address, "\\/", "/"), depth), "/", "\\/");

    from = end;
    if (plain != NONE && plain < from)
      plain = text.find("://", from);
    if (encoded != NONE && encoded < from)
      encoded = FindEncoded(text, from);
    if (escaped != NONE && escaped < from)
      escaped = text.find(ESCAPED, from);
  }
  return out + OutsideForLog(text.substr(from));
}
} // namespace KODI::UTILS::LOG_PRIVACY
