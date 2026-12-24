/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GUIDialogBoxBase.h"
#include "view/GUIViewControl.h"

#include <atomic>
#include <string>
#include <vector>

class CFileItem;
class CFileItemList;

class CGUIDialogSelect : public CGUIDialogBoxBase
{
public:
  CGUIDialogSelect();
  explicit CGUIDialogSelect(int windowid);
  ~CGUIDialogSelect(void) override;
  bool OnMessage(CGUIMessage& message) override;
  bool OnBack(int actionID) override;

  // The caller owns its input and receives only the result of this request.
  struct Request
  {
    std::string heading;
    std::vector<CFileItemPtr> items;
    std::vector<int> selected;
    int autoClose{0};
    std::string countdown; //!< Hades: the heading while autoClose runs, "{0}" being the seconds left
    bool multiple{false};
    bool useDetails{false};
  };

  bool ShowSelection(Request& request, const std::atomic<bool>* abandoned);

  void Reset();
  int  Add(const std::string& strLabel);
  int  Add(const CFileItem& item);
  void SetItems(const CFileItemList& items);
  const CFileItemPtr GetSelectedFileItem() const;
  int GetSelectedItem() const;
  const std::vector<int>& GetSelectedItems() const;
  void EnableButton(bool enable, int label);
  void EnableButton(bool enable, const std::string& label);
  void EnableButton2(bool enable, int label);
  void EnableButton2(bool enable, const std::string& label);
  bool IsButtonPressed();
  bool IsButton2Pressed();
  void Sort(bool bSortOrder = true);
  void SetSelected(int iSelected);
  void SetSelected(const std::string &strSelectedLabel);
  void SetSelected(const std::vector<int>& selectedIndexes);
  void SetSelected(const std::vector<std::string> &selectedLabels);
  /*! \brief Hades: the row that the list opens on where none is selected, with no mark of a choice on it */
  void SetFocusedRow(int row) { m_focusedRow = row; }
  void SetUseDetails(bool useDetails);
  void SetMultiSelection(bool multiSelection);
  void SetButtonFocus(bool buttonFocus);

protected:
  CGUIControl *GetFirstFocusableControl(int id) override;
  void OnWindowLoaded() override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void OnWindowUnload() override;
  void Process(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;

  virtual void OnSelect(int idx);

  CFileItemPtr m_selectedItem;
  std::unique_ptr<CFileItemList> m_vecList;
  CGUIViewControl m_viewControl;

private:
  bool m_bButtonEnabled;
  bool m_bButton2Enabled;
  bool m_bButtonPressed;
  bool m_bButton2Pressed;
  std::string m_buttonLabel;
  std::string m_button2Label;
  bool m_useDetails;
  bool m_multiSelection;
  bool m_focusToButton{};
  bool m_handlingRequest{false};
  std::string m_countdown;

  std::vector<int> m_selectedItems;
  int m_focusedRow{0};
};
