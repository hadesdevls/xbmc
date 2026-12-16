/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace AE
{
//! The audio engine measures the sync error of TrueHD passed through scaled down by this, as Kodi
//! has it (CActiveAE::RunStages(): "underestimate error for TrueHD passthrough"): its packets come
//! in unevenly, and the scaled error keeps that from triggering corrections. The error the engine
//! averages is scaled. Divided by this, it is the error itself, in milliseconds of real time, which
//! a correction of the sync is counted in (CActiveAE::SyncStream()) and the engine tells
//! (CAESyncInfo::error, CEngineStats::UpdateStream()).
constexpr double TRUEHD_SYNC_ERROR_SCALE = 0.45;
} // namespace AE
