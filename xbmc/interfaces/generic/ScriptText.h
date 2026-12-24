/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

/*!
 \brief The answer to the first text that one run of a plug-in asks for.

 The user types the words of a search once, in Hades. The plug-in still asks for them with a
 keyboard of its own, and gets them from here in place of the keyboard:

 - The text belongs to one run. It is given to the interpreter of that run, and to no other.
 - It is given once. A hidden field never gets it, and ends it.
 - It ends with the run, at its time limit, when it is withdrawn, or when the same add-on starts
   another run.

 In every other case the plug-in shows its keyboard as always. Made without a text, it only finds
 out whether the run asks for one: the request is answered as if the user had pressed Back.
 */
class CScriptText
{
public:
  using Clock = std::chrono::steady_clock;

  enum class Reply
  {
    KEYBOARD, //!< not for us: show the keyboard
    TEXT, //!< the text was given
    DECLINED //!< no text, as if the keyboard had been closed
  };

  CScriptText(std::optional<std::string> text, std::chrono::seconds limit);

  //! \brief Keep it for the next run of this exact address, made by whichever window opens it.
  static void Offer(const std::string& url, const std::shared_ptr<CScriptText>& text);

  //! \brief What was offered to this address, if anything. It leaves the offer empty.
  static std::shared_ptr<CScriptText> Take(const std::string& url);

  /*!
   \brief A run of an add-on is about to start, with its text if it has one.
   A text that an earlier run of the same add-on did not ask for ends here.
   */
  static void Starting(const std::string& addonId, const std::shared_ptr<CScriptText>& text);

  //! \brief The run of this text started as this script, or could not start (a negative id).
  void Started(int scriptId);

  //! \brief The run is over, or nobody wants its answer any more.
  void End();

  /*!
   \brief A script asks for text.
   \param addonId, scriptId the script that asks
   \param hidden whether what is typed is hidden, as a password is
   \param[in,out] text set only for Reply::TEXT
   */
  static Reply Answer(std::string_view addonId, long scriptId, bool hidden, std::string& text);

  //! \brief Whether any text waits for a request. Cheap: nothing else is worked out without one.
  static bool Waiting() { return m_waiting > 0; }

  //! \brief Whether the run asked, and this answered.
  bool Asked() const { return m_asked; }

private:
  bool Expired() const { return Clock::now() >= m_end; }
  static void Drop(const CScriptText* text);

  const std::optional<std::string> m_text;
  const Clock::time_point m_end;
  std::string m_addonId;
  std::optional<int> m_scriptId; //!< none while it starts
  std::atomic_bool m_asked{false};

  static std::atomic_int m_waiting;
};
