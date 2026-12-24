/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/PlayerInfoComparison.h"

namespace KODI::SETTINGS::PROFILES::PREVIEW
{
using Comparison = UTILS::PLAYERINFO::CProfileComparison;

//! Local TV owner only. The movie is the engine's video number, the account is
//! the generation returned by ChoicesInUse and the display is the generation of
//! the active output. Supply monotonic milliseconds and complete samples only.
//! Retain the original decision for current. Bind the TV's PresentedPlayerProfile
//! to each reading for shown. Slots are numbered from one.
uint64_t Rules();
UTILS::PLAYERINFO::ProfileRead ForRender(unsigned int video);
std::optional<Comparison::View> Begin(const Comparison::Reading& picture, int slot, uint64_t now);
std::optional<Comparison::View> Observe(const Comparison::Reading& picture, uint64_t now);
uint64_t Switch(const Comparison::Reading& picture, uint64_t now, uint64_t action, bool preview);

uint64_t Propose(const Comparison::Reading& picture, uint64_t now, uint64_t action);

//! Private to the TV. Keep the exact picker identity and the original movie
//! revision together. Never substitute the revision of a newly opened picker.
struct Confirmed
{
  Comparison::Choice decision;
  Comparison::Context context;
  Chosen selected;
};
std::optional<Confirmed> AcceptOnTV(const Comparison::Reading& picture, uint64_t now, uint64_t action);
bool Owns(const std::shared_ptr<const Comparison::Grant>& grant);
void Release(const std::shared_ptr<const Comparison::Grant>& grant);

//! The renderer can end a comparison without waiting for the viewer. It never
//! starts a comparison or extends its deadline. A zero video ends it unconditionally.
bool Active();
void CheckOutput(unsigned int video, uint64_t display, uint64_t now);
} // namespace KODI::SETTINGS::PROFILES::PREVIEW
