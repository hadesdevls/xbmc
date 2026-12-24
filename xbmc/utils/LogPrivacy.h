/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/LogAddress.h"

#include <algorithm>
#include <string>
#include <string_view>

/*!
 * \brief What Kodi's log says of the headers and the query of a request
 *
 * A request of an add-on carries what opens an account: an Authorization header, a cookie, an API
 * key in a header of its own, a token in the query of an address. Kodi's log at debug level wrote
 * their values: the options of an address as CCurlFile and the demuxer of FFmpeg take them (the
 * cookies of the demuxer at any debug level), and every header and argument of a request to the web
 * server, with the user and password of its authentication. A log stays on the system, and it is
 * what a person shares to get help.
 *
 * The name of a header is always written; its value only for a header that says what the request
 * is (its type, its range, its language, its client...), never for one that can carry a secret or
 * say who someone is (credentials, cookies, keys, tokens, the address of a person, an identifier of
 * a device). A name that is not known is taken as one that can. A query is not written: an address
 * is written without it, and the arguments of a request to the web server by their names.
 */
namespace KODI::UTILS::LOG_PRIVACY
{
//! What a value left out of the log is written as (as Kodi wrote the value of Authorization)
constexpr std::string_view HIDDEN = "***********";

//! The headers whose values the log writes: what a request or an answer is, nothing of who asks it
constexpr std::string_view PUBLIC_HEADERS[] = {
    "accept",          "accept-charset",   "accept-datetime",     "accept-encoding",
    "accept-language", "accept-ranges",    "age",                 "allow",
    "cache-control",   "connection",       "content-encoding",    "content-language",
    "content-length",  "content-range",    "content-type",        "date",
    "dnt",             "etag",             "expect",              "expires",
    "front-end-https", "host",             "icy-metadata",        "if-match",
    "if-modified-since", "if-none-match",  "if-range",            "if-unmodified-since",
    "keep-alive",      "last-modified",    "max-forwards",        "origin",
    "pragma",          "range",            "server",              "te",
    "trailer",         "transfer-encoding", "upgrade",            "user-agent",
    "vary",            "via",              "warning",             "x-forwarded-proto",
    "x-http-method-override", "x-requested-with"};

/*!
 * \brief Whether the log may write the value of a header
 * \param header its name, in any case; the name of an option of an address that becomes a header
 *        (CCurlFile, CDVDDemuxFFmpeg) is that of the header. A leading '!', Kodi's mark for a header
 *        whose value stays out of the log, makes it one whose value is never written.
 */
inline bool ValueIsPublic(std::string_view header)
{
  if (!header.empty() && header.front() == '!')
    return false;
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
  return std::ranges::any_of(PUBLIC_HEADERS,
                             [&](std::string_view known)
                             {
                               return known.size() == header.size() &&
                                      std::ranges::equal(known, header, {}, {}, lower);
                             });
}

//! The value of a header as the log writes it: itself (ValueIsPublic()), else HIDDEN
inline std::string_view ValueForLog(std::string_view header, std::string_view value)
{
  return ValueIsPublic(header) ? value : HIDDEN;
}

//! An address or a path as the log writes it: without its query and its fragment, where a token
//! may be; "?..." says that it had one. Nor does it write a key in the path (LogAddress.h)
inline std::string WithoutQuery(std::string_view uri)
{
  const std::size_t at = uri.find_first_of("?#");
  return PathForLog(uri.substr(0, at)) + (at == std::string_view::npos ? "" : "?...");
}

/*!
 * \brief A line of an HTTP request or of its answer as the log writes it (the debug lines of libcurl
 * and of FFmpeg's HTTP protocol, which carry the Authorization and the cookies sent)
 *
 * A header ("Name: value", its name before the first colon and without a space) with its value only
 * where ValueIsPublic(); a request line ("GET /path?query HTTP/1.1") with its target WithoutQuery();
 * any other line (a status line, a sentence) as it is. A '\r' at its end is left out.
 */
inline std::string HttpLineForLog(std::string_view line)
{
  if (!line.empty() && line.back() == '\r')
    line.remove_suffix(1);
  const std::size_t space = line.find(' ');
  // (a pseudo-header of HTTP/2, ":authority: host", has its name after the first colon)
  const std::size_t colon = line.find(':', !line.empty() && line.front() == ':' ? 1 : 0);
  if (colon != std::string_view::npos && colon > 0 && colon < space)
  {
    const std::string_view name = line.substr(0, colon);
    std::string_view value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
      value.remove_prefix(1);
    return std::string{name} + ": " + std::string{ValueForLog(name, value)};
  }
  const std::size_t last = line.rfind(' ');
  if (space != std::string_view::npos && last > space && line.substr(last + 1).starts_with("HTTP/"))
    return std::string{line.substr(0, space + 1)} +
           WithoutQuery(line.substr(space + 1, last - space - 1)) + std::string{line.substr(last)};
  return std::string{line};
}
} // namespace KODI::UTILS::LOG_PRIVACY
