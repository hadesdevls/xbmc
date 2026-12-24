/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/HadesProfilePreview.h"

class CGUIDialogYesNo;

namespace KODI::SETTINGS::PROFILES::PREVIEW
{
//! A private, in-process owner on the TV thread. The TV supplies the movie,
//! output, local choices, detail reader and monotonic milliseconds. A viewer
//! represents a local test client, never a device identity or a remote grant.
class CProfileOwner
{
public:
  struct Viewer {};
  using Client = std::shared_ptr<const Viewer>;
  struct View : Comparison::View
  {
    uint64_t revision{}; //!< same settled publication as the picture details
  };
  using Action = Comparison::Action;

  CProfileOwner() = default;
  CProfileOwner(const CProfileOwner&) = delete;
  CProfileOwner& operator=(const CProfileOwner&) = delete;
  ~CProfileOwner() { Close(); }

  bool Open() const { return m_state.has_value(); }

  uint64_t InviteOnTV(unsigned int movie, unsigned int display, uint64_t now)
  {
    if (Open() || !movie || !display || Active())
      return 0;
    const auto read = ForRender(movie);
    if (!read.decision || !read.sequence || !read.account || !read.rules)
      return 0;
    auto& s = m_state.emplace();
    s.picture.context = {read.account, movie, display, read.rules};
    s.picture.current = read.decision;
    s.sequence = read.sequence;
    s.start = s.now = now;
    return s.step = Next();
  }

  uint64_t Request(const Client& client, uint64_t invitation, uint64_t now)
  {
    if (!client || !Valid(now) || m_state->requested || invitation != m_state->step)
      return 0;
    m_state->viewer = client;
    m_state->requested = true;
    return m_state->step = Next();
  }

  uint64_t AllowOnTV(uint64_t request, uint64_t now)
  {
    if (!Valid(now) || !m_state->requested || m_state->allowed || request != m_state->step)
      return 0;
    m_state->allowed = true;
    m_state->start = now;
    return m_state->step = Next();
  }

  //! A separate TV action selects the one alternative. Wait for the next
  //! whole publication even when another reader already keeps Home awake.
  template<class Window>
  bool CompareOnTV(Window& home, uint64_t permission, int slot, uint64_t now)
  {
    if (!Valid(now) || !m_state->allowed || m_state->grant || permission != m_state->step)
      return false;
    auto& s = *m_state;
    if (slot < 1 || static_cast<size_t>(slot) > s.picture.current->count ||
        slot == s.picture.current->profile + 1)
      return false;
    s.reader = home.AcquirePlayerInfo();
    if (!s.reader || !s.reader->valid)
      return Close();
    s.grant = std::make_shared<const Comparison::Grant>(
        Comparison::Grant{s.start, s.start, UTILS::PLAYERINFO::CReaders::BeforeNextSample()});
    s.picture.reader = s.reader;
    s.picture.permission = s.grant;
    s.slot = slot;
    s.wait = now;
    return true;
  }

  //! Do not allow any answer while the display fields are changing. A
  //! regular synchronous pass will supply its matching receipt before
  //! the next UI frame, even while video is paused.
  void StartPublication()
  {
    if (m_state)
    {
      m_state->complete = false;
      if (m_state->offer)
        m_state->offer->stamp = 0;
    }
  }

  //! A forced change or a failed publication must also invalidate a
  //! gesture that straddled it, even if the next frame settles again.
  void Interrupt()
  {
    StartPublication();
    if (m_state && m_state->offer)
      ++m_state->offer->interruptions;
  }

  //! Only called with a receipt from Home, immediately after finishing the
  //! publication. A missing frame hides the controls while waiting for a flip.
  void Receive(const UTILS::PLAYERINFO::PresentedProfile& receipt, uint64_t now)
  {
    if (!Valid(now) || !m_state->grant)
      return;
    auto& s = *m_state;
    if (receipt.revision <= s.grant->previous || receipt.stamp < s.wait)
      return Interrupt();
    auto next = s.picture;
    next.sample = next.revision = receipt.revision;
    next.settled = true;
    next.processing = receipt.processing;
    next.signal = "dv"; // only a confirmed TV-led frame ever gets a receipt
    if (!next.Bind(receipt))
      return Interrupt();
    const auto view = s.started ? Observe(next, now) : Begin(next, s.slot, now);
    if (!view && !Owns(s.grant))
    {
      Close();
      return;
    }
    s.picture = next;
    s.started = true;
    s.complete = view.has_value();
    if (s.offer)
    {
      if (!view || !view->pending || view->action != s.offer->action)
        return Interrupt();
      s.offer->stamp = next.stamp;
    }
  }

  std::optional<View> Read(const Client& client, uint64_t now)
  {
    if (!Matches(client, now) || !m_state->complete)
      return {};
    const auto view = Observe(m_state->picture, now);
    if (!view)
    {
      Close();
      return {};
    }
    return View{*view, m_state->picture.revision};
  }

  //! Only a temporary change, its undo and a suggestion are viewer actions.
  //! An undo can arrive before the first frame of the alternative.
  uint64_t Change(const Client& client, Action what, uint64_t action, uint64_t now)
  {
    if (!Matches(client, now) || !m_state->started ||
        (!m_state->complete && what != Action::RESTORE))
      return 0;
    auto& s = *m_state;
    if (what == Action::PROPOSE)
    {
      const auto proposed = Propose(s.picture, now, action);
      if (proposed)
        s.offer = std::make_shared<Offer>(Offer{proposed, s.picture.stamp});
      return proposed;
    }
    if (what != Action::PREVIEW && what != Action::RESTORE)
      return 0;
    const auto ticket = Switch(s.picture, now, action, what == Action::PREVIEW);
    if (ticket)
    {
      s.offer.reset();
      s.complete = false;
    }
    return ticket;
  }

  void Disconnect(const Client& client)
  {
    if (m_state && client && client == m_state->viewer.lock())
      Close();
  }

  //! Called by the existing output clock, including while the UI is closed.
  void Check(unsigned int movie, unsigned int display, uint64_t now)
  {
    if (Valid(now) && (m_state->picture.context.movie != movie ||
                       m_state->picture.context.display != display))
      Close();
  }

  void CancelOnTV() { Close(); }

private:
  friend class ::CGUIDialogYesNo;

  // Lifetime belongs exclusively to this proposal on the TV thread. A
  // modal dialog only observes it and cannot keep a canceled offer alive.
  struct Offer
  {
    uint64_t action{};
    uint64_t stamp{};
    uint64_t interruptions{};
  };

  //! Separate TV decision. Hand the exact movie choice back once. This owner
  //! never writes settings or a movie or folder preference.
  std::optional<Confirmed> ConfirmOnTV(uint64_t action, uint64_t now)
  {
    if (!Valid(now) || !m_state->complete)
      return {};
    auto accepted = AcceptOnTV(m_state->picture, now, action);
    if (accepted)
      Close();
    return accepted;
  }

  bool Close()
  {
    if (m_state && m_state->grant)
      Release(m_state->grant);
    m_state.reset();
    return false;
  }

  struct State
  {
    std::weak_ptr<const Viewer> viewer;
    std::shared_ptr<const UTILS::PLAYERINFO::ScopedRequest> reader;
    std::shared_ptr<const Comparison::Grant> grant;
    std::shared_ptr<Offer> offer;
    Comparison::Reading picture;
    uint64_t sequence{};
    uint64_t step{};
    uint64_t start{};
    uint64_t now{};
    uint64_t wait{};
    int slot{};
    bool requested{};
    bool allowed{};
    bool started{};
    bool complete{};
  };
  std::optional<State> m_state;

  static uint64_t Next()
  {
    static std::atomic<uint64_t> serial{};
    return serial.fetch_add(1, std::memory_order_relaxed) + 1;
  }

  bool Valid(uint64_t now)
  {
    if (!m_state)
      return false;
    auto& s = *m_state;
    if (now < s.now || (s.requested && s.viewer.expired()) || (s.reader && !s.reader->valid))
      return Close();
    s.now = now;
    if (s.started)
    {
      if (!Owns(s.grant))
        return Close();
      return true; // the comparison owns both deadlines and the active choice
    }
    if (now - s.start >= (s.allowed ? 600000 : 60000) || (s.grant && now - s.wait >= 1500))
      return Close();
    const auto current = ForRender(static_cast<unsigned int>(s.picture.context.movie));
    if (current.decision != s.picture.current || current.sequence != s.sequence)
      return Close();
    return true;
  }

  bool Matches(const Client& client, uint64_t now)
  {
    return client && Valid(now) && m_state->viewer.lock() == client;
  }
};
} // namespace KODI::SETTINGS::PROFILES::PREVIEW
