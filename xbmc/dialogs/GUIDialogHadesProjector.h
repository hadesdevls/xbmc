/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/ProjectorControl.h"
#include "settings/dialogs/GUIDialogSettingsManualBase.h"
#include "threads/SystemClock.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class CGUIMessage;
class CSettingGroup;
class CVariant;
class ISetting;

/*!
 * \brief Hades: the projector's own controls at the TV (network/ProjectorPanel.h), as the settings of the picture of a
 *        video are: by parts, over the film, with the DialogSettings.xml of the skin.
 *
 *  - What the projector has, how each thing is called and what it can be come from ProjectorCommands.h; where each one
 *    goes, from PartOf(): the page of a phone (network/hadesweb/WebProjector.cpp) has the same.
 *  - What is changed goes out at once, on the thread of the control: nothing here waits for the projector. It is in
 *    sight as it was asked for, and goes back, with the reason, if the projector does not take it.
 *  - It follows the projector while it is open, and keeps the row that has the focus.
 *  - What goes with a kind of film opens in the same place: Back returns to the rest.
 *  - Moving the lens while a film plays, and turning the projector off, are asked first.
 *  - Without a projector, or with one that does not answer, which one it is and its address are here too.
 */
class CGUIDialogHadesProjector : public CGUIDialogSettingsManualBase
{
public:
  CGUIDialogHadesProjector();
  ~CGUIDialogHadesProjector() override;

  bool OnMessage(CGUIMessage& message) override;
  bool OnAction(const CAction& action) override;
  bool OnBack(int actionID) override;
  void FrameMove() override;

protected:
  void OnInitWindow() override;

  // ISettingCallback
  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;

  // CGUIDialogSettingsBase
  bool AllowResettingSettings() const override { return false; }
  std::chrono::milliseconds GetDelayMs() const override;
  std::string GetSettingsLabel(const std::shared_ptr<ISetting>& setting) override;
  void SetDescription(const CVariant& label) override;
  void OnClick(const BaseSettingControlPtr& control) override;
  void SetupView() override;
  bool Save() override { return true; }

  // CGUIDialogSettingsManualBase
  void InitializeSettings() override;

private:
  using Group = std::shared_ptr<CSettingGroup>;
  using Choices = std::vector<std::pair<std::string, std::string>>; //!< each value, and its name

  //! A row: what is done when it is changed or pressed, and how it follows what the projector says
  struct Line
  {
    std::shared_ptr<CSetting> setting;
    std::function<void()> act;
    std::function<void()> follow;
    std::function<bool()> may; //!< asked before it changes
    bool returns{false}; //!< a step to one side or the other: it goes back to its middle after each one
  };

  Group Part(const std::shared_ptr<CSettingCategory>& category, uint32_t label);
  Line& Add(const std::shared_ptr<CSetting>& setting);
  void AddAll(const std::shared_ptr<CSettingCategory>& category);
  void AddItem(const Group& group, PROJECTOR::Item item);
  void AddLens(const Group& group);
  void AddPower(const Group& group);
  //! Which projector it is, its address and its password: those of Settings > System > Projector
  void AddSetUp(const Group& group);
  void AddKinds(const Group& group);
  void AddKind(const Group& group);
  void AddKindItem(const Group& group, PROJECTOR::Item item);
  void AddMore(const Group& group);
  //! A setting of Kodi in the panel: the same one that Settings > System > Projector has
  void AddKept(const Group& group, const std::string& kept, uint32_t label, uint32_t help);
  //! A list where there is much to choose from, or else a spinner
  std::shared_ptr<CSetting> AddChoice(const Group& group,
                                      const std::string& id,
                                      uint32_t label,
                                      uint32_t help,
                                      const std::string& value,
                                      const std::function<Choices()>& choices);
  Choices ChoicesOf(PROJECTOR::Item item) const;

  //! It is chosen and has an address; and it has not answered yet, though it was asked
  bool IsSetUp() const;
  bool IsLost() const;
  //! What it is made of: another one, and the rows are made again
  std::string Shape() const;
  std::string Heading() const;
  void Build();
  void Refresh();
  void Follow();
  void Show(const std::shared_ptr<CSetting>& setting, bool shown) const;
  //! \param id empty: the first of them
  void FocusOn(const std::string& id);
  //! ... now, if it can have the focus: what the projector has not said yet cannot
  bool FocusWanted();
  std::string First() const;
  std::string Focused();
  //! The help of the row that has the focus, again
  void Describe();
  //! Asked of the projector; \param id the row that says it if it is not taken
  void Ask(const std::string& id, const PROJECTOR::Ask& ask);
  void NotTaken(const std::string& id, const PROJECTOR::Ask& ask, PROJECTOR::Outcome outcome);
  void KeepKind(PROJECTOR::Item item, const std::string& value) const;

  PROJECTOR::Look m_look;
  std::map<std::string, Line, std::less<>> m_lines;
  std::map<std::string, std::string, std::less<>> m_labels; //!< of the rows whose name is not a text of Kodi
  std::map<std::string, std::string, std::less<>> m_notes; //!< what a row says before its help
  std::string m_shape;
  std::string m_heading;
  std::string m_focusNext; //!< the row that has the focus once they are made again
  std::string m_wanted; //!< the one that has it as soon as it can
  PROJECTOR::Signal m_kind{PROJECTOR::Signal::NONE}; //!< the kind of film that is open
  bool m_more{false}; //!< the advanced ones are in sight
  bool m_whole{false}; //!< it was asked all that it has: what it did not say is not shown
  bool m_touched{false}; //!< somebody moved in it
  bool m_following{false}; //!< the rows change because the projector says so
  int m_inside{0}; //!< in a message, or in a dialog opened from one: the rows are left as they are
  unsigned int m_said{0}; //!< the last thing asked whose end was seen
  XbmcThreads::EndTime<> m_next;
};
