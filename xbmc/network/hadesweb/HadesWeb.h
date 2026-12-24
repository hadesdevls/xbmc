/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Orders.h"
#include "Service.h"
#include "interfaces/IAnnouncer.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

/*!
 * \brief "Hades in your browser": what the page in a phone's browser has of Kodi (services.hadesweb, off by default)
 *
 * Turned on, it starts the thread of the channel (CService) and asks systemd for the port of the porter, and turned
 * off it stops both: there is no port, no process and no thread then. While it is on, the port is there also where Kodi
 * does not answer (Stop()): a file beside the phones says that it is on, and with no file the units do nothing. What a
 * phone orders is carried out on the application thread, where it is checked against what the TV shows; and what the
 * phones are told is looked at there a few times a second, only while one listens.
 */
class CHadesWeb : private HADESWEB::IApplication, private ANNOUNCEMENT::IAnnouncer
{
public:
  static CHadesWeb& Get();

  //! byHand: somebody at the TV turns it on now
  bool Start(bool byHand = false);
  //! Kodi ends, or changes of profile: the port stays, and who answers there while Kodi does not says so (rescue/Rescue.cpp)
  void Stop();
  //! The setting is off: no port, and nothing of it is there when the PC starts either
  void TurnOff();
  bool Running() const { return m_service.Running(); }

  //! Letting a phone in (CGUIDialogHadesPhone); the application thread
  struct Meeting
  {
    enum class Stage
    {
      CLOSED,
      CODE, //!< the code is on the TV
      ASKS, //!< a phone asks: who
      IN, //!< it was let in, with level
      GONE, //!< it went away, or nobody came in time
    };
    Stage stage{Stage::CLOSED};
    std::string link; //!< what the code says
    int64_t until{0}; //!< in ms of the steady clock
    HADESWEB::Candidate who;
    HADESWEB::Level level{HADESWEB::Level::GUEST};
    int serial{0}; //!< it changed
  };
  void OpenWindow();
  void CloseWindow();
  void Answer(std::optional<HADESWEB::Level> level);
  Meeting Now() const;

  //! Until what was asked before is done and Phones() has it, for whoever shows them after changing one
  void Settle();
  std::vector<HADESWEB::Phone> Phones() const;
  void Remove(const HADESWEB::PhoneId& id);
  void SetLevel(const HADESWEB::PhoneId& id, HADESWEB::Level level);
  void Rename(const HADESWEB::PhoneId& id, const std::string& name);
  //! The keys for home automation (Actions.h)
  std::vector<HADESWEB::ActionKey> Keys() const;
  void AddKey(const HADESWEB::ActionKey& key);
  void RemoveKey(const std::string& id);

  //! What a browser writes to get here, by number and by name; empty: there is no network
  static std::string Address();
  static std::string AddressByName();

  static int64_t Clock();
  //! What a permission is called, on the TV
  static std::string LevelName(HADESWEB::Level level);
  //! Asks systemd for a unit to start, or to stop
  static bool Unit(const char* name, bool start);
  //! A notice where a phone wants what only one that administers may (CInputLevel::MaySetUp()). \return it may
  static bool MaySetUp();

private:
  HADESWEB::CPhones Saved() const;
  CHadesWeb() = default;

  // HADESWEB::IApplication, on the thread of the service
  void Carry(uint64_t ticket, HADESWEB::Level level, const HADESWEB::Order& order) override;
  void Ask(const HADESWEB::Candidate& candidate) override;
  void CandidateGone() override;
  void Save(const std::string& phones) override;
  int64_t Time() override;
  int64_t Watching() override { return m_watching; }
  void Look() override;
  void Log(const std::string& line) override;
  void AtTheDoor() override;

  // ANNOUNCEMENT::IAnnouncer: when what plays began, for the permissions that end
  void Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                const std::string& sender,
                const std::string& message,
                const CVariant& data) override;

  // on the application thread
  void PutAwayNotice();
  void Perform(uint64_t ticket, HADESWEB::Level level, const HADESWEB::Order& order);
  HADESWEB::Result Volume(const HADESWEB::Order& order);
  HADESWEB::Result Write(const HADESWEB::Order& order);
  void Gather();
  void Done(uint64_t ticket,
            HADESWEB::Result result,
            HADESWEB::Bytes&& given = {},
            HADESWEB::CChannel::What what = HADESWEB::CChannel::What::PICTURE);

  HADESWEB::CService m_service{*this};
  std::atomic<int64_t> m_watching{0}; //!< since when, in seconds since 1970; 0: nothing plays

  mutable std::mutex m_mutex;
  Meeting m_meeting;
  std::string m_phones;

  // of the application thread
  HADESWEB::CVolumeLimit m_volume;
  std::string m_typed; //!< what a phone wrote in the dialog for a number
  bool m_asked{false};
  int m_askedSerial{0};
  int64_t m_toldTime{0}; //!< of what plays, in ms, when it was told and how fast it went
  int64_t m_toldAt{0};
  float m_toldSpeed{0.0f};
  std::string m_toldWhat;
  std::string m_marksOf; //!< whose m_marks are: what plays, and how many chapters it has
  std::string m_marks;
};
