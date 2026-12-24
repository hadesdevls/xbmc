/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace XFILE
{
/*!
 * \brief What Kodi learned of an HTTP source while it used it, for the next connection to it.
 *
 * A streaming add-on gives Kodi the address of its resolver, which sends to its CDN with a
 * token in the address; the token runs out after a while, and the CDN may allow only one or two
 * connections to a file. Each connection is a file of its own in Kodi (CCurlFile), and the player
 * opens several: what one learns is kept here for the others.
 *  - Where an address redirected to: a CDN that later refuses the address it sent to (its token
 *    ran out) is asked again at the address it came from, which sends to a new one; and a disc
 *    image, which Kodi opens again and again while it reads its volume, is read for a moment where
 *    its address led, without asking the address (a resolver) each time (FindRecentRedirect()).
 *  - That a file is a disc image, when only the type the server gave it says so (an address
 *    without the extension of an image): Kodi takes an image by its extension everywhere.
 *  - That an address was reached as it is, without a redirect (a HEAD that asked its type): the
 *    player's stream factory, which opens an internet address once to find where it leads before
 *    the reader opens it again, takes that instead of a third request to the server (a live
 *    channel is a stream the server starts and drops for each request).
 *  - The servers that refused a second connection to a file while one was open: their files are
 *    read over one connection from then on.
 *  - The address whose credentials were left out of the address it led to on another server
 *    (CREDENTIALS::CarryOver()), for that address: the request that asks it again sends them.
 *
 * What is learned of an address is kept with the credentials it was asked with (a user and a
 * password, the headers Authorization and Cookie) as a fingerprint of them (Fingerprint()), never
 * as the credentials, and only a request with the same credentials finds it: a request made with
 * other credentials (another account, another session) never takes where the address led for the
 * first one, nor the credentials kept for it. A request without credentials finds what was learned
 * without credentials, as before.
 *
 * Bounded (the latest of each), thread safe; an address is kept without the options Kodi adds after
 * '|', and is never logged whole (its token is in it): see ShortForLog(). A fingerprint is never
 * logged either.
 */
class CHttpSourceMemory
{
public:
  struct Redirect
  {
    std::string origin; //!< the address that was asked
    std::string target; //!< where it sent to, in the end
    std::string mimeType; //!< the type the server gave the file there, if any
    //! the fingerprint of the credentials the address was asked with (Fingerprint()); empty: none
    std::string fingerprint;
    std::chrono::steady_clock::time_point at;
  };

  static constexpr std::size_t MAX_REDIRECTS = 64;
  static constexpr std::size_t MAX_DIRECT = 16;
  static constexpr std::size_t MAX_DISC_IMAGES = 16;
  static constexpr std::size_t MAX_ONE_CONNECTION_HOSTS = 32;
  static constexpr std::size_t MAX_CREDENTIALS = 16;

  //! The address origin, asked with the credentials of this fingerprint (Fingerprint()), led to
  //! target
  static void RememberRedirect(const std::string& origin,
                               const std::string& target,
                               const std::string& mimeType,
                               const std::string& fingerprint);
  //! That this address was reached as it is (no redirect), with the type the server gave it; kept
  //! apart from the redirects, which FindByTarget() looks through
  static void RememberDirect(const std::string& url,
                             const std::string& mimeType,
                             const std::string& fingerprint);
  //! The latest redirect that ended at this address, for a request with the credentials of this
  //! fingerprint: one asked with them. For a request without credentials (the address a redirect
  //! led to is opened without the credentials of the first address when it is on another server,
  //! CREDENTIALS::CarryOver()), the latest one, unless redirects asked with other credentials
  //! ended there too: then none (it cannot be told whose it is).
  static std::optional<Redirect> FindByTarget(const std::string& target,
                                              const std::string& fingerprint);
  //! The latest redirect of this address asked with the credentials of this fingerprint, or that
  //! it was reached as it is with them (its target is then the address itself), if that is not
  //! older than maxAge
  static std::optional<Redirect> FindByOrigin(const std::string& origin,
                                              std::chrono::steady_clock::duration maxAge,
                                              const std::string& fingerprint);
  //! The latest of what was learned of this address with the credentials of this fingerprint, if
  //! it is a redirect (not that the address was reached as it is) and not older than maxAge;
  //! finding it does not make it newer
  static std::optional<Redirect> FindRecentRedirect(const std::string& origin,
                                                    std::chrono::steady_clock::duration maxAge,
                                                    const std::string& fingerprint);

  //! An address whose file is a disc image, though it has not the extension of one
  static void RememberDiscImage(const std::string& url);
  static bool IsKnownDiscImage(std::string_view url);

  //! A server that refused a second connection to a file while one was open
  static void RememberOneConnection(const std::string& host);
  static bool AllowsOneConnection(const std::string& host);
  //! The same for an address: its server's, or that of where it redirected to last
  static bool AllowsOneConnectionFor(const std::string& url);

  //! An address that carries credentials (url, with its options), kept for that address as
  //! CCurlFile asks for it (CREDENTIALS::AddressAsAsked(); compared as Key()) and the fingerprint
  //! of those credentials, and for no other address of its server. Never logged.
  static void RememberCredentials(const std::string& address,
                                  const std::string& fingerprint,
                                  const std::string& url);
  //! The address with credentials kept for this address and the credentials of this fingerprint,
  //! if any (none for no credentials)
  static std::optional<std::string> FindCredentials(const std::string& address,
                                                    const std::string& fingerprint);

  //! A fingerprint of credentials (written as CREDENTIALS::CredentialsOf() writes them): their
  //! SHA-256, after a key made at random for this run of Kodi, in hexadecimal; empty for none.
  //! What the memory keeps and compares in place of the credentials. Never logged.
  static std::string Fingerprint(std::string_view credentials);

  //! The MIME types servers give a disc image (ISO 9660 or UDF)
  static bool IsDiscImageMimeType(std::string_view mimeType);

  //! An address as it is kept: without the options Kodi adds after '|'
  static std::string Key(std::string_view url);
  //! An address for the log, without what may hold a token: "https://host/.../name", and
  //! "https://host/.../***" where that is no name (LOG_PRIVACY::LastPartForLog())
  static std::string ShortForLog(std::string_view url);

  //! For the tests
  static void Clear();
};
} // namespace XFILE
