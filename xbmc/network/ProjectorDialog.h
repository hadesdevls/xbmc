/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief Hades: the projector's own controls in the words of the interface, and at the TV: Settings > System >
 *        Projector > Projector controls. What a page of a phone shows is the same (network/hadesweb/WebProjector.cpp).
 */

#include "ProjectorPanel.h"

#include <string>
#include <string_view>

namespace PROJECTOR
{

//! An item, one of its values, a kind of film, and what became of something asked
std::string ItemText(Item item);
std::string ValueText(const Value& value);
std::string KindText(Signal kind);
std::string OutcomeText(Outcome outcome);
//! A value of an item of that model as it is shown: "2.4", "Low", "164"; as the projector says it where it has no name
std::string ValueText(Item item, uint16_t model, Brand brand, std::string_view value);
//! How it is: on, warming up, or why it does not answer
std::string StateText(const CPanel::Told& told);
//! The name of a lens memory: the one that the person gave it in the projector, or its number
std::string MemoryText(const CPanel::Told& told, int memory);

//! What the projector says that it receives
struct Received
{
  int width{0};
  int height{0};
  int rate{0}; //!< in hundredths of Hz
  std::string depth; //!< in bits
  std::string space;
  std::string colorimetry;
  std::string hdr;
  std::string link;
  std::string why; //!< it receives none that it can show: "No signal", "Out of range"
};
Received ReceivedOf(const CPanel::Told& told);
std::string ReceivedText(const Received& received);

//! At the TV, from the settings; on the application thread
void ShowProjectorControls();

} // namespace PROJECTOR
