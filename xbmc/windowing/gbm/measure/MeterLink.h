/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Calibration.h"

#include <array>
#include <atomic>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::WINDOWING::GBM::MEASURE
{

/*!
 * \brief Hades: the player's side of hades-meter, the program that reads a colour meter (LibreELEC
 *        Hades: packages/mediacenter/hades-meter, whose source has the words of both).
 *
 * That program runs with a user of its own and shut in, because what it reads comes from a USB
 * device that may be anything. So what it says is not trusted here either: a line that is too long,
 * that has a word that is not one of those that there are, or a number that cannot be, ends the
 * connection, and is an error like any other.
 *
 * One thread uses it, and any other may Cancel().
 */
class CMeterLink
{
public:
  struct Meter
  {
    std::string model; //!< "i1d3"
    std::string name; //!< for people
    std::string version; //!< of its own program; may be empty
    enum class Black
    {
      NO,
      MAY, //!< its dark is better read with it covered
      MUST, //!< it does not read without that
    } black = Black::NO;
    bool ambient = false; //!< it reads the light of the room
    //! it can be told the light of a display (a .ccss), not only a matrix for one (a .ccmx)
    bool lights = false;
    //! it reads every display in the same way, and can be told of none (a Spyder3): what it says of a
    //! colour may be far off, but with a matrix (Wanted::ownWhite)
    bool alike = false;
  };
  struct Type
  {
    std::string word; //!< "oled"
    std::string name; //!< as the program calls it
  };

  explicit CMeterLink(std::string socket = "/run/hades-meter/meter.sock", double seconds = 75.0);
  ~CMeterLink();
  CMeterLink(const CMeterLink&) = delete;
  CMeterLink& operator=(const CMeterLink&) = delete;

  // Each of these returns an empty string, or the word of what happened: one of hades-meter's
  // ("none", "gone", "misread"...), "absent" (there is no such program), "stopped" (Cancel()) or
  // "nonsense" (it said what it should not)
  /*!
   * \brief The meter; nothing of what had been chosen before is of this one
   * \param codes those that some meters ask for before they do anything (Codes.h). The program is told them only if
   *        this one asks. "codes": it does, and there are none; "locked": none of them is its own
   */
  std::string Open(std::string_view codes = {});
  /*!
   * \brief The kind of display that it looks at: a word of KINDS, or "any"
   *
   * A meter that does not have it takes the most like it of those that it has: Chosen() says which.
   */
  std::string Choose(std::string_view kind);
  //! what: "spectra NAME", or why not
  std::string Correct(std::string_view file, std::string& what);
  std::string Black(); //!< with the meter covered, or on its cap
  std::string Ambient(double& lux);
  Reading Read(double* seconds = nullptr);
  /*!
   * \brief The meter was unplugged: another connection, with what had been chosen on this one
   *
   * It may be asked again and again until the meter is there ("none", or "busy" while the program
   * of the connection before is still ending; "another": there is one, and it is not of that kind):
   * what had been chosen is kept until then.
   */
  std::string Again();

  const Meter& What() const { return m_meter; }
  const std::vector<Type>& Types() const { return m_types; }
  const std::string& Chosen() const { return m_chosen; }
  bool IsOpen() const { return m_fd >= 0; }
  void Close();
  void Cancel() { m_cancelled = true; }
  bool Cancelled() const { return m_cancelled; }

  static constexpr std::array<std::string_view, 11> KINDS{
      "lcd",  "lcd-wide", "lcd-qd", "lcd-gb",         "lcd-ccfl", "mini-led",
      "oled", "qd-oled",  "laser",  "laser-phosphor", "lamp"};
  static constexpr size_t MOST_FILE = 1024 * 1024; //!< of a correction (CORRECTION_MOST_BYTES of hades-meter)

private:
  std::string Connect();
  std::string Greet(bool codes);
  std::string Say(std::string_view line, std::string_view data = {});
  std::string Hear(std::string& line);
  std::string Ask(std::string_view line, std::string_view first, std::string& rest,
                  std::string_view data = {});
  std::string Nonsense();

  std::string m_socket;
  double m_seconds;
  int m_fd = -1;
  std::string m_heard;
  Meter m_meter;
  std::vector<Type> m_types;
  std::string m_chosen;
  std::string m_file;
  std::string m_codes;
  std::atomic<bool> m_cancelled{false};
};

} // namespace KODI::WINDOWING::GBM::MEASURE
