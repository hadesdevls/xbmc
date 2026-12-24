/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Phones.h"

#include "Actions.h"

#include <algorithm>
#include <charconv>
#include <span>

namespace HADESWEB
{
namespace
{
constexpr std::string_view FIRST_LINE = "hades-web 1";
constexpr int64_t SAVE_USE_EVERY = 60 * 60;

template<typename T>
bool Number(std::string_view text, T& out)
{
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
  // (as std::to_string() writes it: no sign, no zeros before it)
  return error == std::errc() && end == text.data() + text.size() && out >= 0 && (text[0] != '0' || text.size() == 1);
}

//! What is before the next separator, taken off the text
std::string_view Take(std::string_view& text, char separator)
{
  const size_t at = std::min(text.find(separator), text.size());
  const std::string_view part = text.substr(0, at);
  text.remove_prefix(std::min(at + 1, text.size()));
  return part;
}

//! The code point at the start of a text in UTF-8 that is known to be good, and its bytes
std::pair<uint32_t, size_t> Letter(std::string_view text)
{
  const auto at = [&text](size_t i) { return static_cast<uint32_t>(static_cast<uint8_t>(text[i])); };
  if (at(0) < 0x80)
    return {at(0), 1};
  if (at(0) < 0xE0)
    return {(at(0) & 0x1F) << 6 | (at(1) & 0x3F), 2};
  if (at(0) < 0xF0)
    return {(at(0) & 0x0F) << 12 | (at(1) & 0x3F) << 6 | (at(2) & 0x3F), 3};
  return {(at(0) & 0x07) << 18 | (at(1) & 0x3F) << 12 | (at(2) & 0x3F) << 6 | (at(3) & 0x3F), 4};
}

bool Shows(uint32_t c)
{
  // controls; the brackets and the dollar of Kodi's labels; what is seen as nothing or turns the line round
  if (c < 0x20 || (c >= 0x7F && c < 0xA0) || c == '[' || c == ']' || c == '$' || c == 0xAD || c == 0x061C ||
      c == 0xFEFF || c == 0x3164 || c == 0x115F || c == 0x1160 || c == 0xFFA0 || c == 0x2800 || c == 0x034F ||
      c == 0x17B4 || c == 0x17B5 || (c >= 0x180B && c <= 0x180F) || (c >= 0xFE00 && c <= 0xFE0F))
    return false;
  if ((c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) ||
      (c >= 0xFFF0 && c <= 0xFFFF) || (c >= 0xE000 && c <= 0xF8FF) || c >= 0xE0000)
    return false;
  return true;
}
} // namespace

std::string Hex(View data)
{
  constexpr std::string_view digits = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : data)
  {
    out += digits[b >> 4];
    out += digits[b & 15];
  }
  return out;
}

bool Unhex(std::string_view text, std::span<uint8_t> out)
{
  if (text.size() != out.size() * 2)
    return false;
  for (size_t i = 0; i < out.size(); ++i)
  {
    int value = 0;
    for (const char c : text.substr(i * 2, 2))
    {
      const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
      if (digit < 0)
        return false;
      value = value * 16 + digit;
    }
    out[i] = static_cast<uint8_t>(value);
  }
  return true;
}

PhoneId IdOf(const Key& pub)
{
  Key hash{};
  PhoneId id{};
  if (CRYPTO::Sha256({AsView("hades-web phone"), pub}, hash))
    std::copy_n(hash.begin(), id.size(), id.begin());
  return id;
}

std::string CleanName(std::string_view name, size_t most)
{
  std::string out;
  size_t letters = 0;
  if (!IsUtf8(name))
    return out;
  while (!name.empty() && letters < most)
  {
    const auto [c, size] = Letter(name);
    const bool space = c == ' ' || c == 0xA0 || c == 0x3000 || (c >= 0x2000 && c <= 0x200A);
    if (space ? !out.empty() && out.back() != ' ' : Shows(c))
    {
      out.append(space ? std::string_view(" ") : name.substr(0, size));
      ++letters;
    }
    name.remove_prefix(size);
  }
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out;
}

bool HasEnded(const Phone& phone, int64_t now, int64_t watching)
{
  if (now < CLOCK_IS_SET)
    return false;
  // (a video that began before the clock was set, or that the clock was set back from, counts as begun now)
  const int64_t when = watching >= CLOCK_IS_SET && watching <= now ? watching : now;
  const bool guest = phone.level == Level::GUEST;
  const int64_t from = guest ? phone.since : std::max(phone.since, phone.used);
  return from >= CLOCK_IS_SET && when - from >= (guest ? GUEST_LASTS : UNUSED_LASTS);
}

void CNewKeys::Made(std::string_view id, const PhoneId& by, int64_t now)
{
  std::erase_if(m_made, [now](const One& one) { return now - one.at >= TOLD_FOR_MS; });
  m_made.push_back({std::string(id), by, now});
}

bool CNewKeys::Tells(std::string_view id, const PhoneId& phone, int64_t now) const
{
  return std::ranges::any_of(m_made, [&](const One& one)
                             { return one.id == id && one.by == phone && now - one.at < TOLD_FOR_MS; });
}

bool CPhones::Read(std::string_view text, bool byKey)
{
  *this = CPhones();
  CPhones read;
  const auto no = [this]
  {
    *this = CPhones();
    return false;
  };
  if (text.size() > 64 * 1024 || text.empty() || text.back() != '\n' || Take(text, '\n') != FIRST_LINE)
    return no();
  std::string_view line = Take(text, '\n');
  if (Take(line, ' ') != "key" || !Unhex(line, read.m_own.secret) ||
      !CRYPTO::PublicKey(read.m_own.secret, read.m_own.pub))
    return no();
  read.m_hasKey = true;
  while (!text.empty())
  {
    line = Take(text, '\n');
    if (line.starts_with("action "))
    {
      ActionKey key;
      Take(line, ' ');
      key.id = Take(line, ' ');
      const bool secret = Unhex(Take(line, ' '), key.secret);
      std::string_view may = Take(line, ' ');
      const bool cut = may.ends_with(',');
      while (!may.empty())
        key.may.emplace_back(Take(may, ','));
      key.name = line;
      if (!secret || cut || !read.AddKey(key))
        return no();
      continue;
    }
    Phone phone;
    int level = 0;
    if (Take(line, ' ') != "phone" || !Unhex(Take(line, ' '), phone.pub) || !Number(Take(line, ' '), level) ||
        !(byKey ? level == static_cast<int>(Level::RESCUE) : AsLevel(level).has_value()) ||
        !Number(Take(line, ' '), phone.since) || !Number(Take(line, ' '), phone.used) ||
        read.m_phones.size() == MOST)
      return no();
    phone.level = static_cast<Level>(level);
    phone.saved = phone.used;
    phone.id = IdOf(phone.pub);
    phone.name = CleanName(line);
    if (phone.name != line || read.Find(phone.id))
      return no();
    read.m_phones.push_back(phone);
  }
  *this = read;
  return true;
}

std::string CPhones::Text() const
{
  std::string out(FIRST_LINE);
  out += "\nkey " + Hex(m_own.secret) + "\n";
  for (const Phone& phone : m_phones)
    out += "phone " + Hex(phone.pub) + " " + std::to_string(static_cast<int>(phone.level)) + " " +
           std::to_string(phone.since) + " " + std::to_string(phone.used) + " " + phone.name + "\n";
  for (const ActionKey& key : m_keys)
  {
    out += "action " + key.id + " " + Hex(key.secret) + " ";
    for (size_t i = 0; i < key.may.size(); ++i)
      out += (i ? "," : "") + key.may[i];
    out += " " + key.name + "\n";
  }
  return out;
}

std::pair<std::string_view, std::string_view> InTwo(std::string_view text)
{
  const size_t at = text.find("\naction ");
  return at == std::string_view::npos ? std::pair(text, std::string_view()) : std::pair(text.substr(0, at + 1), text.substr(at + 1));
}

const ActionKey* CPhones::FindKey(std::string_view id) const
{
  const auto key = std::ranges::find(m_keys, id, &ActionKey::id);
  return key == m_keys.end() ? nullptr : &*key;
}

bool CPhones::AddKey(const ActionKey& key)
{
  const bool good = key.id.size() == 8 && std::ranges::all_of(key.id, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); });
  if (!good || m_keys.size() >= MOST_KEYS || FindKey(key.id) || key.name.empty() || CleanName(key.name) != key.name ||
      key.may.empty() || key.may.size() > MOST_ACTIONS ||
      !std::ranges::all_of(key.may, [&key](const std::string& name)
                           { return FindAction(name) && std::ranges::count(key.may, name) == 1; }))
    return false;
  m_keys.push_back(key);
  return true;
}

bool CPhones::RemoveKey(std::string_view id)
{
  return std::erase_if(m_keys, [id](const ActionKey& key) { return key.id == id; }) > 0;
}

bool CPhones::MakeKey()
{
  m_hasKey = m_own.Make();
  return m_hasKey;
}

const Phone* CPhones::Find(const PhoneId& id) const
{
  const auto phone = std::ranges::find_if(m_phones, [&id](const Phone& p) { return p.id == id; });
  return phone == m_phones.end() ? nullptr : &*phone;
}

Phone* CPhones::Get(const PhoneId& id)
{
  return const_cast<Phone*>(Find(id));
}

std::string CPhones::OwnName(const std::string& name, const PhoneId& id) const
{
  std::string own = name;
  for (size_t n = 2; n < MOST + 2; ++n)
  {
    if (std::ranges::none_of(m_phones, [&](const Phone& p) { return p.name == own && p.id != id; }))
      break;
    const std::string number = " " + std::to_string(n);
    own = CleanName(name, LETTERS - number.size()) + number;
  }
  return own;
}

bool CPhones::Add(const Key& pub, std::string_view name, Level level, int64_t now)
{
  const int64_t when = now >= CLOCK_IS_SET ? now : 0;
  Phone* phone = Get(IdOf(pub));
  if (!phone)
  {
    if (m_phones.size() >= MOST)
      return false;
    phone = &m_phones.emplace_back();
    phone->pub = pub;
    phone->id = IdOf(pub);
  }
  phone->name = OwnName(CleanName(name), phone->id);
  phone->level = level;
  phone->since = when;
  phone->used = phone->saved = when;
  return true;
}

bool CPhones::Remove(const PhoneId& id)
{
  return std::erase_if(m_phones, [&id](const Phone& p) { return p.id == id; }) > 0;
}

bool CPhones::SetLevel(const PhoneId& id, Level level, int64_t now)
{
  Phone* phone = Get(id);
  if (!phone)
    return false;
  // (a guest from now on is one until the next day, whenever it was let in)
  if (level == Level::GUEST && phone->level != level)
    phone->since = now >= CLOCK_IS_SET ? now : 0;
  phone->level = level;
  return true;
}

bool CPhones::SetName(const PhoneId& id, std::string_view name)
{
  Phone* phone = Get(id);
  const std::string clean = CleanName(name);
  if (!phone || clean.empty())
    return false;
  phone->name = OwnName(clean, id);
  return true;
}

bool CPhones::Used(const PhoneId& id, int64_t now)
{
  Phone* phone = Get(id);
  if (!phone || now < CLOCK_IS_SET)
    return false;
  // let in, or last used, before the clock was set, or with it ahead: from now on
  bool save = false;
  if (phone->since == 0 || phone->since > now)
  {
    phone->since = now;
    save = true;
  }
  phone->used = now;
  if (phone->saved > now || now - phone->saved >= SAVE_USE_EVERY)
  {
    phone->saved = now;
    save = true;
  }
  return save;
}

} // namespace HADESWEB
