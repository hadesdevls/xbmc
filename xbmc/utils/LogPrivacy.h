/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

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
//! may be; "?..." says that it had one
inline std::string WithoutQuery(std::string_view uri)
{
  const std::size_t at = uri.find_first_of("?#");
  if (at == std::string_view::npos)
    return std::string{uri};
  return std::string{uri.substr(0, at)} + "?...";
}
} // namespace KODI::UTILS::LOG_PRIVACY
