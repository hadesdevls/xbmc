/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPcmControl.h"
#include "AEPeqImport.h"
#include "AEPeqProcessor.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace AE::PEQ
{
struct Equalizer
{
  using Content = Filters;
  using Processor = PEQ::Processor;
  static std::unique_ptr<Processor> Make(const Filters* filters, const SOUND::Output& output);

  static constexpr std::string_view TITLE = "# LibreELEC Hades PCM equalizer 1 ";
  static constexpr size_t MAX_FILE = MAX_BYTES + 128;
  static std::string Write(const SOUND::Choice<Filters>& choice);
  static std::optional<SOUND::Choice<Filters>> Parse(std::string text);
};

using SOUND::Output;
using SOUND::Place;
using Choice = SOUND::Choice<Filters>;
using Control = SOUND::Control<Equalizer>;
} // namespace AE::PEQ

extern template class AE::SOUND::Control<AE::PEQ::Equalizer>;
