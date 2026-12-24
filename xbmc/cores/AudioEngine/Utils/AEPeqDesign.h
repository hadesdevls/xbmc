/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqText.h"

#include <span>

namespace AE::PEQ
{
struct Biquad
{
  double b0, b1, b2, a1, a2;
  bool operator==(const Biquad&) const = default;
};

struct Path
{
  double gain{1};
  std::vector<Biquad> sections;
  bool Neutral() const { return gain == 1 && sections.empty(); }
};

// The filters of each speaker of an output, in its order. The volume of all of
// them is lowered by the same amount, which keeps their balance. The failure
// is the line of a filter that this rate cannot carry.
[[nodiscard]] std::variant<Failure, std::vector<Path>> Prepare(const Profile& profile,
                                                               double loweredDb,
                                                               std::span<const AEChannel> speakers,
                                                               unsigned int sampleRate);

// Whether any speaker sounds different.
[[nodiscard]] bool ChangesSound(const Profile& profile);

// How far the volume has to go down, in steps of 0.1 dB, so that the preamp
// covers the highest point of the curve of every speaker. It holds for all the
// rates at which an output can open. Not for the audio thread.
[[nodiscard]] double MissingDb(const Profile& profile);
} // namespace AE::PEQ
