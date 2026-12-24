/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Keyboard.h"

#include "LanguageHook.h"
#include "SystemAddon.h"
#include "guilib/GUIKeyboardFactory.h"
#include "interfaces/generic/ScriptText.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/Variant.h"

using namespace KODI::MESSAGING;

namespace XBMCAddon
{
  namespace xbmc
  {

    Keyboard::Keyboard(const String& line /* = nullString*/, const String& heading/* = nullString*/, bool hidden/* = false*/)
      : strDefault(line), strHeading(heading), bHidden(hidden)
    {
    }

    Keyboard::~Keyboard() = default;

    void Keyboard::doModal(int autoclose)
    {
      // Who asks can only be read while this thread holds the interpreter.
      const bool waiting = languageHook && CScriptText::Waiting();
      const String addonId = waiting ? languageHook->GetAddonId() : emptyString;
      const long scriptId = waiting ? languageHook->GetInvokerId() : -1;

      const HADESWEB::CInputLevel::CSystemAsks asks(IsOfSystem(languageHook));
      DelayedCallGuard dg(languageHook);
      if (waiting)
      {
        std::string written;
        const auto reply = CScriptText::Answer(addonId, scriptId, bHidden, written);
        if (reply != CScriptText::Reply::KEYBOARD)
        {
          bConfirmed = reply == CScriptText::Reply::TEXT;
          strText = bConfirmed ? written : strDefault;
          return;
        }
      }

      // using keyboardfactory method to get native keyboard if there is.
      strText = strDefault;
      std::string text(strDefault);
      bConfirmed = CGUIKeyboardFactory::ShowAndGetInput(text, CVariant{strHeading}, true, bHidden, autoclose * 1000);
      strText = text;
    }

    void Keyboard::setDefault(const String& line)
    {
      strDefault = line;
    }

    void Keyboard::setHiddenInput(bool hidden)
    {
      bHidden = hidden;
    }

    void Keyboard::setHeading(const String& heading)
    {
      strHeading = heading;
    }

    String Keyboard::getText()
    {
      return strText;
    }

    bool Keyboard::isConfirmed()
    {
      return bConfirmed;
    }
  }
}

