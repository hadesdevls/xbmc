/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_LIMITS_H
#define DVBRIDGE_LIMITS_H
/* Hades: the largest picture the bridge takes in as a source. The transport it goes out in is the
   3840x2160
 * raster; a source larger than that (a 4096-wide DCI picture, a surface of the decoder's pool is at
 * most
 * 4096x2304) is scaled down to its place on the raster by libplacebo, as a source smaller than its
 * place is
 * scaled up. Its place stays on the raster (dvbridge_prepare_why()). */
#define DVBRIDGE_SOURCE_MAX_WIDTH 4096
#define DVBRIDGE_SOURCE_MAX_HEIGHT 2304
#endif
