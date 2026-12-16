/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "filesystem/HttpAddress.h"
#include "filesystem/HttpSourceMemory.h"
#include "utils/log.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \brief The credentials of an address go to its own server only.
 *
 * An address may carry credentials: a user name and a password, and the options after its '|'
 * that become the headers Authorization and Cookie (Kodi's option "cookie" included). libcurl,
 * when it follows a redirect, does not send them to another server: another scheme, host or port
 * (Curl_auth_allowed_to_host()). Kodi went on with the address the redirect sent to and gave it
 * back what libcurl had held: the stream factory, and the probe of a disc image behind an address
 * that does not say so, gave that address the options and credentials of the first one, and
 * CCurlFile sent them with each request that started again at it (a seek). The server that the
 * redirect chose received them all.
 *
 * The address a redirect led to now gets the options of the first one without the credentials
 * when it is on another server (CarryOver()), and CCurlFile sends the credentials of an address to
 * the server of that address only; they are kept for that address (CHttpSourceMemory), for the
 * request that asks it again when the server it sent to refuses the address later (a token that
 * ran out). Another address of the same server, with credentials of its own, never gets them; nor
 * does a request for the same address with other credentials (another session): what the memory
 * learns of an address is kept with a fingerprint of the credentials it was asked with
 * (FingerprintOf()).
 */
namespace XFILE::CREDENTIALS
{
//! An address as CCurlFile asks for it (ParseAndCorrectUrl()), and as the memory of its redirects
//! keeps it (CHttpSourceMemory::Key()): of its translated scheme, without its options, without its
//! user and password where it has both (libcurl is given them apart), and encoded as libcurl takes
//! it (HttpAddress.h)
inline std::string AddressAsAsked(CURL url)
{
  url.SetProtocol(url.GetTranslatedProtocol());
  url.SetProtocolOptions("");
  return HTTP_ADDRESS::Encoded(!url.GetUserName().empty() && !url.GetPassWord().empty()
                                   ? url.GetWithoutUserDetails()
                                   : url.Get());
}

//! The scheme, host and port of an address as they are compared: in lower case, with the default
//! port of the scheme when the address gives none
inline std::string Origin(std::string_view scheme, std::string_view host, int port)
{
  auto lower = [](std::string_view text)
  {
    std::string out{text};
    std::ranges::transform(out, out.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
  };
  const std::string s{lower(scheme)};
  if (port <= 0)
    port = s == "http" ? 80 : s == "https" ? 443 : s == "ftp" ? 21 : s == "ftps" ? 990 : 0;
  return s + "://" + lower(host) + ":" + std::to_string(port);
}

inline std::string OriginOf(const CURL& url)
{
  return Origin(url.GetTranslatedProtocol(), url.GetHostName(), url.GetPort());
}

//! True for the name of an option, or of a header, that carries credentials: Authorization and
//! Cookie, in any case, also with the '!' that keeps the value of a header out of the log
inline bool IsCredential(std::string_view name)
{
  if (!name.empty() && name.front() == '!')
    name.remove_prefix(1);
  auto is = [name](std::string_view what)
  {
    return std::ranges::equal(name, what, [](unsigned char a, unsigned char b)
                              { return std::tolower(a) == std::tolower(b); });
  };
  return is("authorization") || is("cookie");
}

//! A name or a value of the options of an address, decoded as in an address
inline std::string DecodedOption(std::string_view text)
{
  std::string out;
  for (std::size_t i = 0; i < text.size(); i++)
  {
    const bool escaped = text[i] == '%' && i + 2 < text.size() &&
                         std::isxdigit(static_cast<unsigned char>(text[i + 1])) &&
                         std::isxdigit(static_cast<unsigned char>(text[i + 2]));
    if (escaped)
    {
      out += static_cast<char>(std::stoi(std::string(text.substr(i + 1, 2)), nullptr, 16));
      i += 2;
    }
    else
      out += text[i] == '+' ? ' ' : text[i];
  }
  return out;
}

//! The options of an address (what follows its '|': name=value pairs joined by '&', each name
//! encoded as in an address) without those that carry credentials
inline std::string WithoutCredentials(std::string_view options)
{
  std::string kept;
  std::size_t at = 0;
  while (at <= options.size())
  {
    const std::size_t end = std::min(options.find('&', at), options.size());
    const std::string_view pair = options.substr(at, end - at);
    if (!pair.empty() && !IsCredential(DecodedOption(pair.substr(0, pair.find('=')))))
    {
      if (!kept.empty())
        kept += '&';
      kept += pair;
    }
    at = end + 1;
  }
  return kept;
}

//! True when the address carries credentials: a user name or a password, or an option that
//! IsCredential()
inline bool CarriesCredentials(const CURL& url)
{
  return !url.GetUserName().empty() || !url.GetPassWord().empty() ||
         WithoutCredentials(url.GetProtocolOptions()) != url.GetProtocolOptions();
}

//! One credential as CredentialsOf() writes it: its kind, then its value after its length (no
//! two lists of credentials are written alike)
inline std::string Credential(std::string_view kind, std::string_view value)
{
  std::string out{kind};
  out += ':';
  out += std::to_string(value.size());
  out += ':';
  out += value;
  out += '\n';
  return out;
}

//! The credentials an address carries, written for CHttpSourceMemory::Fingerprint(): its user, its
//! password and its options that IsCredential() (by name in lower case, without the '!', and the
//! value decoded), each a Credential(), in order; empty without any. The same for the same
//! credentials however the address and its other options are written.
inline std::string CredentialsOf(const CURL& url)
{
  std::vector<std::string> list;
  if (!url.GetUserName().empty())
    list.push_back(Credential("user", url.GetUserName()));
  if (!url.GetPassWord().empty())
    list.push_back(Credential("password", url.GetPassWord()));
  const std::string_view options{url.GetProtocolOptions()};
  std::size_t at = 0;
  while (at <= options.size())
  {
    const std::size_t end = std::min(options.find('&', at), options.size());
    const std::string_view pair = options.substr(at, end - at);
    const std::size_t equals = pair.find('=');
    std::string name = DecodedOption(pair.substr(0, equals));
    if (!pair.empty() && IsCredential(name))
    {
      if (name.front() == '!')
        name.erase(0, 1);
      std::ranges::transform(name, name.begin(), [](unsigned char c)
                             { return static_cast<char>(std::tolower(c)); });
      list.push_back(Credential(
          name, equals == std::string_view::npos ? "" : DecodedOption(pair.substr(equals + 1))));
    }
    at = end + 1;
  }
  std::ranges::sort(list);
  std::string out;
  for (const std::string& credential : list)
    out += credential;
  return out;
}

//! The fingerprint of the credentials an address carries (CHttpSourceMemory::Fingerprint()):
//! empty without any
inline std::string FingerprintOf(const CURL& url)
{
  return CHttpSourceMemory::Fingerprint(CredentialsOf(url));
}

/*!
 * \brief The options and credentials of an address given to the address it led to (a redirect):
 * all of them on the same server; on another, the options without the credentials, which libcurl
 * did not send there either. Credentials left out are kept for the first address, as CCurlFile
 * asks for it, and their fingerprint (CHttpSourceMemory::RememberCredentials(), AddressAsAsked(),
 * FingerprintOf()).
 * \return true when credentials were left out
 */
inline bool CarryOver(const CURL& from, CURL& to)
{
  if (OriginOf(from) == OriginOf(to))
  {
    to.SetProtocolOptions(from.GetProtocolOptions());
    to.SetUserName(from.GetUserName());
    to.SetPassword(from.GetPassWord());
    return false;
  }
  to.SetProtocolOptions(WithoutCredentials(from.GetProtocolOptions()));
  if (!CarriesCredentials(from))
    return false;
  CHttpSourceMemory::RememberCredentials(AddressAsAsked(from), FingerprintOf(from), from.Get());
  CLog::Log(LOGINFO,
            "CREDENTIALS: {} leads to another server, {}: the credentials of the address are kept "
            "for it, on its own server",
            CHttpSourceMemory::ShortForLog(from.Get()), CHttpSourceMemory::ShortForLog(to.Get()));
  return true;
}
} // namespace XFILE::CREDENTIALS
