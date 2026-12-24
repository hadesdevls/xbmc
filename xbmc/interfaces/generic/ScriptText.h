/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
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
   another run for the user.

 In every other case the plug-in shows its keyboard as always. Made without a text, it only finds
 out whether the run asks for one: every request is answered as if the user had pressed Back.

 A run in the background, which fills a list that the user may not even be looking at, never opens
 a keyboard. What it asks for beyond the words it was given, if any, is answered the same way. It
 shows nothing else either: see IsQuiet().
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

  enum class Run
  {
    OPEN, //!< the user opened it, and can type what it asks for
    BACKGROUND
  };

  CScriptText(std::optional<std::string> text, std::chrono::seconds limit, Run run = Run::OPEN);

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

  //! \brief The run is over.
  void End();

  //! \brief Nobody wants the answer of the run any more. It goes on in the background, to its end.
  void Leave();

  /*!
   \brief A script asks for text.
   \param addonId, scriptId the script that asks
   \param hidden whether what is typed is hidden, as a password is
   \param[in,out] text set only for Reply::TEXT
   */
  static Reply Answer(std::string_view addonId, long scriptId, bool hidden, std::string& text);

  /*!
   \brief Whether a script is a run in the background, which may show nothing on the screen.
   \param asks whether the user would have had to see or answer what it wants to show, see Called()
   */
  static bool IsQuiet(std::string_view addonId, long scriptId, bool asks);

  //! \brief Whether any text waits for a request. Cheap: nothing else is worked out without one.
  static bool Waiting() { return m_waiting > 0; }

  //! \brief Whether there are words to give, and not only a request to find out about.
  bool HasText() const { return m_text.has_value(); }

  //! \brief Whether the run asked, and this answered.
  bool Asked() const { return m_asked; }

  //! \brief Whether the run, in the background, wanted the user to see or answer something.
  bool Called() const { return m_called; }

  /*!
   \brief Whether the run is over and asked for nothing.
   Not the opposite of Asked(): a run can be answered by the user, or lose its text before it asks.
   */
  bool NeverAsked() const { return m_neverAsked; }

private:
  bool Expired() const { return Clock::now() >= m_end; }
  static void Drop(const CScriptText* text);
  static std::shared_ptr<CScriptText> Find(std::unique_lock<std::mutex>& guard,
                                           std::string_view addonId,
                                           long scriptId);

  const std::optional<std::string> m_text;
  const Clock::time_point m_end;
  std::string m_addonId;
  std::optional<int> m_scriptId; //!< none while it starts
  bool m_background;
  bool m_used{false}; //!< there was a request, or there will be no answer for one
  bool m_over{false}; //!< in the background: the script can still be running
  bool m_followed{false}; //!< in the background: the add-on started another run
  std::atomic_bool m_asked{false};
  std::atomic_bool m_called{false};
  std::atomic_bool m_neverAsked{false};

  static std::atomic_int m_waiting;
};
