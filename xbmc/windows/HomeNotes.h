/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::HOME
{
// The add-on of a plug-in address, or nothing where the address is not a plain one: with a user, a
// port, protocol options, control characters or no add-on at all.
inline std::string_view PluginId(std::string_view url)
{
  constexpr std::string_view PROTOCOL = "plugin://";
  if (!url.starts_with(PROTOCOL) || url.find('|') != std::string_view::npos ||
      std::ranges::any_of(url, [](unsigned char c) { return c < 0x20 || c == 0x7f; }))
    return {};
  url.remove_prefix(PROTOCOL.size());
  const auto id = url.substr(0, url.find_first_of("/?#"));
  const bool plain = std::ranges::all_of(id,
                                         [](char c)
                                         {
                                           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                                  (c >= '0' && c <= '9') || c == '.' || c == '-' ||
                                                  c == '_' || c == '+';
                                         });
  return plain ? id : std::string_view{};
}

namespace TEXT
{
// Stands for the words of the search in a remembered address. No address can hold it.
constexpr char BLANK = '\x1a';

inline std::string Escape(std::string_view text, auto keep)
{
  constexpr char HEX[] = "0123456789ABCDEF";
  std::string result;
  for (const unsigned char c : text)
  {
    if (keep(c))
      result += static_cast<char>(c);
    else
      result += {'%', HEX[c >> 4], HEX[c & 15]};
  }
  return result;
}

inline std::string EncodeUrl(std::string_view text)
{
  return Escape(text,
                [](unsigned char c)
                {
                  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
                });
}

inline std::string Decode(std::string_view text, bool plusIsSpace)
{
  const auto digit = [](char c)
  {
    if (c >= '0' && c <= '9')
      return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
  };
  std::string result;
  for (size_t i = 0; i < text.size(); ++i)
  {
    if (text[i] == '%' && i + 2 < text.size() && digit(text[i + 1]) >= 0 && digit(text[i + 2]) >= 0)
    {
      result += static_cast<char>(digit(text[i + 1]) * 16 + digit(text[i + 2]));
      i += 2;
    }
    else
      result += plusIsSpace && text[i] == '+' ? ' ' : text[i];
  }
  return result;
}

inline std::string Lower(std::string text)
{
  std::ranges::transform(text, text.begin(),
                         [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
  return text;
}
} // namespace TEXT

/*!
 \brief Where the words of a search went in the address of its results.

 An add-on that asks for text and then opens another folder puts the words in that address. The next
 search can go there at once, with other words. Nothing is learned where that is not certain: words
 that are part of the addresses it started from, or too short, or that are not a value of their own.
 \return the address with TEXT::BLANK in place of the words, or empty
 */
inline std::string LearnAnswer(std::string_view entry,
                               std::string_view parent,
                               std::string_view results,
                               const std::string& words)
{
  using namespace TEXT;
  const auto id = PluginId(entry);
  const std::string wanted = Lower(words);
  if (id.empty() || PluginId(results) != id || words.size() < 3 ||
      Lower(Decode(entry, true)).find(wanted) != std::string::npos ||
      Lower(Decode(parent, true)).find(wanted) != std::string::npos)
    return {};

  // A value inside a longer one, as in "Results for ...", with nothing of a word around it.
  const auto isWord = [](unsigned char c)
  {
    return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c == '_' || c == '-' || c == '.';
  };
  bool found = false;
  const auto replace = [&](std::string_view raw) -> std::string
  {
    const std::string value = Decode(raw, true);
    if (Lower(value) == wanted)
    {
      found = true;
      return std::string(1, BLANK);
    }
    const auto at = value.find(words);
    const auto end = at + words.size();
    if (at == std::string::npos || (at > 0 && isWord(value[at - 1])) ||
        (end < value.size() && isWord(value[end])))
      return std::string(raw);
    return EncodeUrl(value.substr(0, at)) + BLANK + EncodeUrl(value.substr(end));
  };

  std::string answer(results.substr(0, id.data() - entry.data() + id.size()));
  results.remove_prefix(answer.size());
  const auto query = std::min(results.find('?'), results.size());
  size_t begin = 0;
  // Path segments up to the query, then the values of its options.
  for (size_t i = 0; i <= results.size(); ++i)
  {
    const bool inQuery = i > query;
    const bool ends = i == results.size() || i == query || (!inQuery && results[i] == '/') ||
                      (inQuery && (results[i] == '&' || results[i] == ';'));
    const bool names = inQuery && !ends && results[i] == '=' &&
                       results.substr(begin, i - begin).find('=') == std::string_view::npos;
    if (!ends && !names)
      continue;
    const auto part = results.substr(begin, i - begin);
    answer += ends && i > begin ? replace(part) : std::string(part);
    if (i < results.size())
      answer += results[i];
    begin = i + 1;
  }
  return found ? answer : std::string{};
}

//! \brief The address of the results for these words.
inline std::string FillAnswer(std::string_view answer, std::string_view words)
{
  std::string url;
  for (const char c : answer)
  {
    if (c == TEXT::BLANK)
      url += TEXT::EncodeUrl(words);
    else
      url += c;
  }
  return url;
}

// What Home knows of a plug-in folder that its reference (Pin) cannot say.
struct Note
{
  enum class Kind : char
  {
    NAME = 'n', //!< the folder itself is an add-on or a favourite
    FOLDER = 'f', //!< chosen in the add-on
    ACTION = 'a' //!< an entry of an add-on that opens no folder of its own, such as "New search"
  };

  //! \brief Value of answer: the folder itself lists the results, once it has the words.
  static constexpr std::string_view SAME = "*";
  //! \brief Value of answer: the folder asks for nothing, and only opens.
  static constexpr std::string_view OPENS = "-";

  Kind kind{Kind::NAME};
  std::string url;
  std::string parent; //!< the folder of an ACTION
  std::string name; //!< chosen by the user, or found when the folder was
  std::string answer; //!< SAME, OPENS, an address with TEXT::BLANK, or empty while not known

  bool Valid() const
  {
    const auto id = PluginId(url);
    std::string plain = answer;
    std::ranges::replace(plain, TEXT::BLANK, '_');
    return !id.empty() && (kind != Kind::ACTION || PluginId(parent) == id) &&
           (kind == Kind::ACTION || parent.empty()) &&
           (answer.empty() || answer == SAME || answer == OPENS ||
            (plain != answer && PluginId(plain) == id));
  }
};

/*!
 \brief The notes of a profile, in a file of its own.

 Addresses of add-ons can hold private data, so they stay out of the settings of the skin, which any
 skin file can show. The file holds data only: nothing in it is ever run.
 */
class Notes
{
public:
  static constexpr size_t MAX_NOTES = 64;
  static constexpr size_t MAX_FIELD = 8192;
  static constexpr std::string_view HEADER = "hades-home 1\n";

  //! \brief Read the notes. A line that does not hold up is left out, never repaired.
  static Notes Parse(std::string_view file)
  {
    Notes notes;
    if (!file.starts_with(HEADER))
      return notes;
    file.remove_prefix(HEADER.size());
    while (!file.empty() && notes.m_items.size() < MAX_NOTES)
    {
      const auto end = file.find('\n');
      if (end == std::string_view::npos)
        break; // an unfinished line
      auto line = file.substr(0, end);
      file.remove_prefix(end + 1);

      std::vector<std::string> fields;
      while (fields.size() < 6)
      {
        const auto tab = line.find('\t');
        fields.push_back(TEXT::Decode(line.substr(0, tab), false));
        if (tab == std::string_view::npos)
          break;
        line.remove_prefix(tab + 1);
      }
      if (fields.size() != 5 || fields[0].size() != 1 ||
          (fields[0][0] != 'n' && fields[0][0] != 'f' && fields[0][0] != 'a'))
        continue;
      notes.Set({static_cast<Note::Kind>(fields[0][0]), fields[1], fields[2], fields[3], fields[4]});
    }
    return notes;
  }

  std::string Save() const
  {
    if (m_items.empty())
      return {};
    const auto field = [](std::string_view text)
    { return TEXT::Escape(text, [](unsigned char c) { return c >= 0x20 && c != '%' && c != 0x7f; }); };
    std::string file(HEADER);
    for (const auto& note : m_items)
      file += static_cast<char>(note.kind) + ('\t' + field(note.url)) + '\t' + field(note.parent) +
              '\t' + field(note.name) + '\t' + field(note.answer) + '\n';
    return file;
  }

  const std::vector<Note>& All() const { return m_items; }

  const Note* Find(std::string_view url) const
  {
    const auto it = std::ranges::find(m_items, url, &Note::url);
    return it == m_items.end() ? nullptr : &*it;
  }

  bool Set(Note note)
  {
    if (!note.Valid() || note.url.size() > MAX_FIELD || note.parent.size() > MAX_FIELD ||
        note.name.size() > MAX_FIELD || note.answer.size() > MAX_FIELD)
      return false;
    const auto it = std::ranges::find(m_items, note.url, &Note::url);
    if (it != m_items.end())
      *it = std::move(note);
    else if (m_items.size() < MAX_NOTES)
      m_items.push_back(std::move(note));
    else
      return false;
    return true;
  }

  //! \brief Forget every folder that is not on Home any more.
  void Keep(auto wanted)
  {
    std::erase_if(m_items, [&wanted](const Note& note) { return !wanted(note.url); });
  }

private:
  std::vector<Note> m_items;
};
} // namespace KODI::HOME
