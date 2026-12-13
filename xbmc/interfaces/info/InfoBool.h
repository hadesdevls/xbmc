/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/guiinfo/GUIInfoValue.h"

#include <memory>
#include <string>
#include <utility>

class CGUIListItem;
class CGUIInfoManager;

namespace INFO
{
/*!
 \ingroup info
 \brief Base class, wrapping boolean conditions and expressions
 */
class InfoBool
{
public:
  InfoBool(const std::string &expression, int context, unsigned int &refreshCounter);
  virtual ~InfoBool() = default;

  virtual void Initialize(CGUIInfoManager* infoMgr) { m_infoMgr = infoMgr; }

  /*! \brief Get the value of this info bool
   This is called to update (if dirty) and fetch the value of the info bool
   \param contextWindow the context (window id) where this condition is being evaluated
   \param item the item used to evaluate the bool
   */
  inline bool Get(int contextWindow, const CGUIListItem* item = nullptr)
  {
    // Hades: the value kept here is the application's thread's, refreshed once a frame
    // (CGUIInfoManager::ResetCache()); another thread (a job, an add-on, JSON-RPC) wrote it at the
    // same time, so it evaluates the condition without it (Evaluate())
    if (!KODI::GUILIB::GUIINFO::CGUIInfoThread::MayChange()) [[unlikely]]
      return Evaluate(contextWindow, item);
    if (item && m_listItemDependent)
    {
      // Per-item results must not replace the value cached for Get(ctx, nullptr)
      const bool cached = m_value;
      Update(contextWindow, item);
      return std::exchange(m_value, cached);
    }
    if (m_refreshCounter != m_parentRefreshCounter || m_refreshCounter == 0)
    {
      Update(contextWindow, nullptr);
      m_refreshCounter = m_parentRefreshCounter;
    }
    return m_value;
  }

  bool operator==(const InfoBool &right) const
  {
    return (m_context == right.m_context &&
            m_expression == right.m_expression);
  }

  bool operator<(const InfoBool &right) const
  {
    if (m_context < right.m_context)
      return true;
    else if (m_context == right.m_context)
      return m_expression < right.m_expression;
    else
      return false;
  }

  /*! \brief Update the value of this info bool
   This is called if and only if the info bool is dirty, allowing it to update it's current value
   */
  virtual void Update(int contextWindow, const CGUIListItem* item) {}

  /*! \brief Hades: the value of the condition now, worked out without changing anything that this
   object keeps (its value, the order of an expression's parts): what Get() gives a thread other
   than the application's (CGUIInfoThread)
   */
  virtual bool Evaluate(int contextWindow, const CGUIListItem* item) const { return m_value; }

  const std::string &GetExpression() const { return m_expression; }
  bool ListItemDependent() const { return m_listItemDependent; }
protected:
  bool m_value = false; ///< current value
  int m_context;               ///< contextual information to go with the condition
  bool m_listItemDependent = false; ///< do not cache if a listitem pointer is given
  std::string  m_expression;   ///< original expression
  CGUIInfoManager* m_infoMgr;

private:
  unsigned int m_refreshCounter = 0;
  unsigned int &m_parentRefreshCounter;
};

typedef std::shared_ptr<InfoBool> InfoPtr;
};
