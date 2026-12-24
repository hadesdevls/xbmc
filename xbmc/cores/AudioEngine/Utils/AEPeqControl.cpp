/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqControl.h"

namespace AE::PEQ
{
std::unique_ptr<Processor> Equalizer::Make(const Filters* filters, const SOUND::Output& output)
{
  std::vector<Path> paths;
  if (filters)
    paths = Prepare(filters->profile, filters->loweredDb, output.speakers, output.sampleRate);
  return std::make_unique<Processor>(std::move(paths), output.sampleRate);
}
} // namespace AE::PEQ

template class AE::SOUND::Control<AE::PEQ::Equalizer>;
