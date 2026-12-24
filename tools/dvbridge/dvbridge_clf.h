/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_CLF_H
#define DVBRIDGE_CLF_H

/*
 * Hades: a Common LUT Format file (.clf) of the Academy of Motion Picture Arts and Sciences, as its public
 * specification says (version 3.0, https://docs.acescentral.com/clf/specification/), read into the steps of a chain
 * (dvbridge_lut::next) that are applied one after the other, each exactly as the file asks:
 *   Matrix (3 x 3 and 3 x 4), LUT1D (one curve or three, up to 65536 points, rawHalfs), LUT3D (trilinear, which it is
 *   where the file does not say, and tetrahedral), Range, Log, Exponent and ASC_CDL, in all their styles.
 * A step takes what the one before gives as it is, outside of [0, 1] too; a table holds what is outside of its points at
 * its ends (the specification does not say). The depths only say the scale of the numbers. What the last step gives is
 * the signal of the display, in full range.
 *
 * What it does not do is refused, and why says what: a LUT1D of halfDomain, more steps than DVBRIDGE_LUT_STEPS, a file
 * of a version after 3, and any element or attribute that the specification does not have.
 */

#include "dvbridge_lut.h"

struct dvbridge_lut *dvbridge_clf_parse(const void *bytes, size_t size, char *why, size_t why_size);

#endif
