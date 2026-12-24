/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqDesign.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace AE::PEQ
{
// A confirmed PCM opening. The account is the persistent Kodi profile ID.
// Opening zero denotes an unavailable, ambiguous or unconfirmed output.
struct Output
{
  int account;
  uint64_t opening;
  unsigned int sampleRate;
  std::vector<AEChannel> layout;
  bool operator==(const Output&) const = default;
};

enum class InputError
{
  TOO_LARGE,
  SHORT_READ,
  EXTRA_DATA,
  UNREADABLE,
  ALREADY_READ,
  CANCELLED
};

struct Preview
{
  Profile profile; // Only the speakers of the output, in their order.
  double loweredDb; // What the volume goes down because the preamp of the file is not enough.
  std::vector<Path> paths;
};

class Selection;

// The worker receives one request. Both entry points share that single attempt.
// It never holds a reference to the dialog, the selection or an audio buffer.
class Import
{
public:
  class Candidate
  {
  public:
    const Preview& Contents() const { return *m_view; }

  private:
    friend class Import;
    friend class Selection;
    Candidate(std::stop_token token, Preview view);
    std::stop_token m_token;
    std::shared_ptr<const Preview> m_view;
  };

  using Result = std::variant<InputError, Failure, Candidate>;
  [[nodiscard]] Result Load(std::istream& input, uint64_t length) const;
  const Output& Destination() const { return m_output; }

private:
  friend class Selection;
#if defined(TARGET_LINUX)
  friend Result LoadLocal(const Import& request, const std::string& path);
#endif
  explicit Import(Output output);
  std::optional<Result> Claim() const;
  Result MakePreview(std::string_view text) const;
  Output m_output;
  std::stop_source m_cancel;
  mutable std::atomic_flag m_started{};
};

#if defined(TARGET_LINUX)
// Worker only. Pass the absolute path on the selected local mount, without
// aliases or URI translation. No path is saved with the resulting preview.
[[nodiscard]] Import::Result LoadLocal(const Import& request, const std::string& path);
#endif

// All selection operations run on the owner thread. The worker only loads a preview.
// Bind again on a device or user change, and unbind during logout and reopen.
class Selection
{
public:
  using Ticket = std::shared_ptr<const Import>;
  using View = std::shared_ptr<const Preview>;

  Selection() = default;
  Selection(const Selection&) = delete;
  Selection& operator=(const Selection&) = delete;
  ~Selection() { Cancel(); }

  void Bind(std::optional<Output> output);
  [[nodiscard]] Ticket Begin();
  bool Pending(const Ticket& ticket) const;
  bool Cancel(const Ticket& ticket);
  // The owner may need to reserve an output stage. Leave both the current
  // and the previous choice intact if that fails, including during Undo.
  using Accept = std::function<bool(const Selection&)>;
  bool Confirm(const Import::Candidate& candidate, const Accept& accept = {});
  bool Disable();
  bool Undo(const Accept& accept = {});
  bool CanUndo() const { return m_canUndo; }
  View Current() const { return m_current; }

private:
  friend class Processor;
  void Cancel();
  std::optional<Output> m_output;
  std::shared_ptr<Import> m_pending;
  View m_current;
  View m_previous;
  bool m_canUndo{};
};
} // namespace AE::PEQ
