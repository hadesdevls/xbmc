/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Byte ranges of a file over HTTP for MatroskaHeaderRead.h, with libcurl, on an easy and a multi
// handle that the caller gives already set up (in Kodi: the session of the server that the
// player's own opening of the file takes next, DllLibCurlGlobal::easy_acquire(), so that it finds
// the connection open in the multi handle). One request at a time, each answered as asked or the
// reading ends there: nothing is ever asked again.
// - The first request is the GET of the first range, "Range: bytes=0-65535": the server accepts
//   byte ranges if it answers 206 with a Content-Range that gives the length of the file. Any other
//   answer (a 200 with the whole file) is cut at the end of its headers, before its body: nothing
//   of the file is taken.
// - Then GETs of bounded ranges, each of which must be a 206 of exactly that range of a file of
//   that length, without a content coding; anything else is cut at the end of its headers, and a
//   body longer than asked where it passes that length.
// - An HTTP error (429, 403...) or a network error ends the reading. stop() (the user, Kodi
//   closing) and the deadline end it within 100 ms; the transfer then closes its connection.
// Pure but for libcurl, so that a host test runs it against a local server.

#include "DVDDemuxers/MatroskaHeaderRead.h"

#define CURL CURL_HANDLE
#include <curl/curl.h>
#undef CURL

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace MKV_EDITIONS::HTTP
{

enum class Failure
{
  NONE,
  NO_RANGES, //!< the server answered the first range with the whole file: cut at its headers
  HTTP_ERROR, //!< an HTTP error (429, 403...): not asked again
  NETWORK, //!< a network error: not tried again
  NOT_THE_PART, //!< not the range asked: cut at its headers, or where it passes the length asked
  STOPPED, //!< the caller stopped it
  LATE, //!< the deadline
};

class RangeSource : public HEADER::ByteSource
{
public:
  RangeSource(CURL_HANDLE* easy,
              CURLM* multi,
              std::string url,
              std::function<bool()> stop,
              std::chrono::steady_clock::time_point deadline)
    : m_easy(easy),
      m_multi(multi),
      m_url(std::move(url)),
      m_stop(std::move(stop)),
      m_deadline(deadline)
  {
  }

  //! The first range, [0, firstBytes): true when the server sends it as a part (and Size() is
  //! known); it is kept, and Fetch() gives it without asking again
  bool Begin(int64_t firstBytes)
  {
    Transfer t{this, 0, firstBytes, &m_first, true};
    if (!Perform(t))
      return false;
    if (static_cast<int64_t>(m_first.size()) != t.length)
      return Fail(Failure::NOT_THE_PART, "the server sent " + std::to_string(m_first.size()) +
                                             " of the " + std::to_string(t.length) +
                                             " bytes of the first range");
    // the place the file is, after redirections, for the ranges (as CCurlFile::Open() keeps it)
    char* effective = nullptr;
    if (curl_easy_getinfo(m_easy, CURLINFO_EFFECTIVE_URL, &effective) == CURLE_OK && effective &&
        *effective)
      m_url = effective;
    return true;
  }

  //! The length of the file, known already (from Begin() of a source for the same place, whose Url()
  //! this one was given): Fetch() without asking for the first range again
  void Known(int64_t size) { m_size = size; }

  bool Fetch(int64_t offset, int64_t length, std::string& out) override
  {
    out.clear();
    if (offset >= 0 && length > 0 && offset + length <= static_cast<int64_t>(m_first.size()))
    {
      out = m_first.substr(static_cast<size_t>(offset), static_cast<size_t>(length));
      return true;
    }
    if (length <= 0 || m_size <= 0 || offset < 0 || offset + length > m_size)
      return Fail(Failure::NOT_THE_PART, "a range outside the file");
    Transfer t{this, offset, length, &out, false};
    if (!Perform(t))
      return false;
    if (static_cast<int64_t>(out.size()) != length)
      return Fail(Failure::NOT_THE_PART, "the server sent " + std::to_string(out.size()) +
                                             " of the " + std::to_string(length) + " bytes asked");
    return true;
  }

  int64_t Size() const { return m_size; }
  //! where the file is, after the redirections of Begin()
  const std::string& Url() const { return m_url; }
  int Requests() const { return m_requests; }
  int64_t Bytes() const { return m_bytes; } //!< bodies taken
  Failure GetFailure() const { return m_failure; }
  long Status() const { return m_status; }
  const std::string& Why() const { return m_why; }

private:
  struct Response
  {
    long status = 0;
    std::string contentRange;
    std::string contentEncoding;
  };

  enum class Cut
  {
    NONE,
    HEADERS, //!< not the part asked: cut at the end of its headers
    LONGER, //!< a body longer than asked: cut where it passed it
  };

  struct Transfer
  {
    RangeSource* self;
    int64_t offset;
    int64_t length; // of the first range: as much of the file as there is, once it is known
    std::string* out;
    bool first;
    Response response{};
    bool accepted = false;
    Cut cut = Cut::NONE;
  };

  static std::string_view Trim(std::string_view s)
  {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
      s.remove_prefix(1);
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
      s.remove_suffix(1);
    return s;
  }

  static bool Identity(const std::string& coding)
  {
    return coding.empty() || HEADER::DETAIL::SameNoCase(coding, "identity");
  }

  static bool Number(std::string_view s, int64_t& out)
  {
    if (s.empty() || s.size() > 18)
      return false;
    out = 0;
    for (const char c : s)
    {
      if (c < '0' || c > '9')
        return false;
      out = out * 10 + (c - '0');
    }
    return true;
  }

  //! "bytes FROM-TO/TOTAL"
  static bool ContentRange(std::string_view value, int64_t& from, int64_t& to, int64_t& total)
  {
    value = Trim(value);
    if (value.size() < 6 || !HEADER::DETAIL::SameNoCase(value.substr(0, 5), "bytes"))
      return false;
    value = Trim(value.substr(5));
    const size_t dash = value.find('-');
    const size_t slash = value.find('/');
    if (dash == std::string_view::npos || slash == std::string_view::npos || slash < dash)
      return false;
    return Number(value.substr(0, dash), from) &&
           Number(value.substr(dash + 1, slash - dash - 1), to) &&
           Number(value.substr(slash + 1), total) && from <= to && to < total;
  }

  //! At the end of the headers of the answer: a 206 of the range asked, without a content coding.
  //! For the first range the length of the file is known here: the part is the start of the file,
  //! as much of it as was asked or as there is.
  bool IsThePart(Transfer& t)
  {
    const Response& r = t.response;
    int64_t from = 0;
    int64_t to = 0;
    int64_t total = 0;
    if (r.status != 206 || !Identity(r.contentEncoding) ||
        !ContentRange(r.contentRange, from, to, total))
      return false;
    if (t.first)
    {
      if (from != 0 || to != std::min(t.length, total) - 1)
        return false;
      m_size = total;
      t.length = to + 1;
      return true;
    }
    return from == t.offset && to == t.offset + t.length - 1 && total == m_size;
  }

  static size_t OnHeader(char* buffer, size_t size, size_t count, void* user)
  {
    auto* t = static_cast<Transfer*>(user);
    const size_t n = size * count;
    const std::string_view line = Trim(std::string_view(buffer, n));
    if (line.empty())
    {
      // the end of the headers of an answer: a redirection is followed and an error ends the
      // transfer by itself (CURLOPT_FAILONERROR); anything else must be the part asked, or the
      // transfer is cut here, before its body
      const long status = t->response.status;
      if (status < 200 || status >= 300)
        return n;
      if (!t->self->IsThePart(*t))
      {
        t->cut = Cut::HEADERS;
        return 0;
      }
      t->accepted = true;
      return n;
    }
    if (line.substr(0, 5) == "HTTP/")
    {
      // a new answer (after a redirection): its own headers only
      t->response = Response{};
      t->accepted = false;
      const size_t space = line.find(' ');
      int64_t status = 0;
      if (space != std::string_view::npos && Number(line.substr(space + 1, 3), status))
        t->response.status = static_cast<long>(status);
      return n;
    }
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos)
      return n;
    const std::string_view name = Trim(line.substr(0, colon));
    const std::string_view value = Trim(line.substr(colon + 1));
    if (HEADER::DETAIL::SameNoCase(name, "content-range"))
      t->response.contentRange = std::string(value);
    else if (HEADER::DETAIL::SameNoCase(name, "content-encoding"))
      t->response.contentEncoding = std::string(value);
    return n;
  }

  static size_t Ignore(char*, size_t size, size_t count, void*) { return size * count; }

  static size_t OnBody(char* buffer, size_t size, size_t count, void* user)
  {
    auto* t = static_cast<Transfer*>(user);
    const size_t n = size * count;
    if (!t->out || !t->accepted)
    {
      t->cut = Cut::HEADERS;
      return 0;
    }
    if (static_cast<int64_t>(t->out->size() + n) > t->length)
    {
      t->cut = Cut::LONGER;
      return 0;
    }
    t->out->append(buffer, n);
    t->self->m_bytes += static_cast<int64_t>(n);
    return n;
  }

  bool Fail(Failure f, std::string why)
  {
    if (m_failure == Failure::NONE)
    {
      m_failure = f;
      m_why = std::move(why);
    }
    return false;
  }

  //! One request, never repeated
  bool Perform(Transfer& t)
  {
    if (m_failure != Failure::NONE)
      return false;
    if (m_stop && m_stop())
      return Fail(Failure::STOPPED, "stopped");
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                          m_deadline - std::chrono::steady_clock::now())
                          .count();
    if (left <= 0)
      return Fail(Failure::LATE, "not within the deadline");
    const std::string range =
        std::to_string(t.offset) + "-" + std::to_string(t.offset + t.length - 1);
    curl_easy_setopt(m_easy, CURLOPT_URL, m_url.c_str());
    curl_easy_setopt(m_easy, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(m_easy, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(m_easy, CURLOPT_ACCEPT_ENCODING, "identity");
    curl_easy_setopt(m_easy, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(m_easy, CURLOPT_HEADERFUNCTION, &RangeSource::OnHeader);
    curl_easy_setopt(m_easy, CURLOPT_HEADERDATA, &t);
    curl_easy_setopt(m_easy, CURLOPT_WRITEFUNCTION, &RangeSource::OnBody);
    curl_easy_setopt(m_easy, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(m_easy, CURLOPT_NOPROGRESS, 1L);
    curl_easy_setopt(m_easy, CURLOPT_TIMEOUT_MS, static_cast<long>(left));
#if LIBCURL_VERSION_NUM >= 0x075700
    // a transfer stopped while a name is still being resolved does not wait for the resolver
    curl_easy_setopt(m_easy, CURLOPT_QUICK_EXIT, 1L);
#endif
    m_requests++;
    if (curl_multi_add_handle(m_multi, m_easy) != CURLM_OK)
      return Fail(Failure::NETWORK, "curl could not start the request");
    CURLcode result = CURLE_OK;
    bool done = false;
    bool stopped = false;
    bool late = false;
    while (true)
    {
      int running = 0;
      const CURLMcode code = curl_multi_perform(m_multi, &running);
      int queued = 0;
      while (CURLMsg* message = curl_multi_info_read(m_multi, &queued))
        if (message->msg == CURLMSG_DONE && message->easy_handle == m_easy)
        {
          result = message->data.result;
          done = true;
        }
      if (done || code != CURLM_OK || running == 0)
        break;
      if (m_stop && m_stop())
      {
        stopped = true;
        break;
      }
      if (std::chrono::steady_clock::now() >= m_deadline)
      {
        late = true;
        break;
      }
      curl_multi_poll(m_multi, nullptr, 0, 100, nullptr);
    }
    curl_multi_remove_handle(m_multi, m_easy);
    // t goes away with this call: nothing of it is left in the handle
    curl_easy_setopt(m_easy, CURLOPT_HEADERFUNCTION, &RangeSource::Ignore);
    curl_easy_setopt(m_easy, CURLOPT_HEADERDATA, nullptr);
    curl_easy_setopt(m_easy, CURLOPT_WRITEFUNCTION, &RangeSource::Ignore);
    curl_easy_setopt(m_easy, CURLOPT_WRITEDATA, nullptr);
    long status = 0;
    curl_easy_getinfo(m_easy, CURLINFO_RESPONSE_CODE, &status);
    m_status = status;
    if (stopped)
      return Fail(Failure::STOPPED, "stopped");
    if (late)
      return Fail(Failure::LATE, "not within the deadline");
    if (!done)
      return Fail(Failure::NETWORK, "curl ended the request without a result");
    if (t.cut == Cut::HEADERS && t.first && status != 206)
      return Fail(Failure::NO_RANGES,
                  "the server answered the first range with HTTP " + std::to_string(status) +
                      ": it does not send byte ranges; cut at its headers, nothing of the file "
                      "taken");
    if (t.cut == Cut::HEADERS)
      return Fail(Failure::NOT_THE_PART, "the server answered HTTP " + std::to_string(status) +
                                             " without the range asked: cut at its headers");
    if (t.cut == Cut::LONGER)
      return Fail(Failure::NOT_THE_PART,
                  "the server sent more than the range asked: cut where it passed it");
    if (result == CURLE_OK)
      return true;
    if (result == CURLE_HTTP_RETURNED_ERROR)
      return Fail(Failure::HTTP_ERROR,
                  "the server answered HTTP " + std::to_string(status) + ": not asked again");
    if (result == CURLE_OPERATION_TIMEDOUT)
      return Fail(Failure::LATE, "not within the deadline");
    return Fail(Failure::NETWORK,
                std::string("network: ") + curl_easy_strerror(result) + ": not tried again");
  }

  CURL_HANDLE* m_easy;
  CURLM* m_multi;
  std::string m_url;
  std::function<bool()> m_stop;
  std::chrono::steady_clock::time_point m_deadline;
  std::string m_first; //!< the first range, as Begin() read it
  int64_t m_size = 0;
  int m_requests = 0;
  int64_t m_bytes = 0;
  long m_status = 0;
  Failure m_failure = Failure::NONE;
  std::string m_why;
};

struct Read
{
  HEADER::Result header; //!< what was read, when failure is NONE
  Failure failure = Failure::NONE;
  std::string why; //!< of the failure
  int requests = 0;
  int64_t bytes = 0; //!< bodies taken
  int64_t size = 0; //!< of the file, as the server gave it
};

//! The editions of the Matroska file at url, read by byte ranges (see above)
inline Read ReadEditions(CURL_HANDLE* easy,
                         CURLM* multi,
                         const std::string& url,
                         std::function<bool()> stop,
                         std::chrono::steady_clock::time_point deadline,
                         int64_t maxBytes = HEADER::MAX_BYTES)
{
  RangeSource source(easy, multi, url, std::move(stop), deadline);
  Read read;
  if (source.Begin(std::min(HEADER::FIRST_BYTES, maxBytes)))
  {
    read.size = source.Size();
    read.header = HEADER::ReadHeader(source, source.Size(), maxBytes);
  }
  read.failure = source.GetFailure();
  read.why = source.Why();
  read.requests = source.Requests();
  read.bytes = source.Bytes();
  return read;
}

} // namespace MKV_EDITIONS::HTTP
