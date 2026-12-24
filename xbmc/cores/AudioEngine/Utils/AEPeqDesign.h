/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqText.h"

#include <stop_token>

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
  double peakBound{1}; // Sample peak estimate for an input bounded by unity.
  bool Neutral() const { return gain == 1 && sections.empty(); }
};

struct Preview
{
  Profile profile;
  std::vector<Path> paths; // Same order as the speaker layout in profile.
};

struct DesignError
{
  enum class Reason
  {
    CANCELLED,
    UNSTABLE,
    INSUFFICIENT_HEADROOM,
    INDETERMINATE
  };
  Reason reason;
  AEChannel speaker;
  size_t line;
};

using DesignResult = std::variant<Failure, DesignError, Preview>;

// Prepare all speakers away from the audio thread. This never changes an active profile.
// A caller must also confirm that the same user, device and layout are still current.
[[nodiscard]] DesignResult Prepare(std::string_view text,
                                   std::span<const AEChannel> layout,
                                   unsigned int sampleRate,
                                   const Limits& limits,
                                   std::stop_token stop = {});
} // namespace AE::PEQ
