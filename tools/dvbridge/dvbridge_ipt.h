/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the matrices of the IPT-PQ-c2 tunnel. A licensed core sends Dolby Vision in IPT-PQ-c2 whatever
 * the profile: Dolby's own core (IDK 2.6) on an Amlogic player, read on the user's player in TV-led
 * output with five films of profiles 5, 7 and 8.1 (read on 2026-11-24), sent these
 * matrices, the same for every film and every frame, a profile 5 title with its own matrices among
 * them. ETSI GS CCM 001 V1.1.1 allows it (6.2.2, table 6: signal_color_space 2) and gives no matrices
 * for it. In the units of the DM header: YCCtoRGB (IPT -> L'M'S', 13 fractional bits: its first column
 * 8194, not the 8192 of the RPUs of profile 5 as dovi_tool writes them), its offsets (28) and RGBtoLMS
 * (the crosstalk of L, M and S, 14: 17080 and -348, not 17081 and -349). Sent as the bytes
 * 2002 031f 0691 2002 fc5b 0443 2002 010b ea57, 00000000 08000000 08000000,
 * 42b8 fea4 fea4 fea4 42b8 fea4 fea4 fea4 42b8, byte for byte those of the licensed core. The packer
 * converts with their exact inverses (dvbridge_source_to_ipt()), so a display decodes what was
 * encoded. (Until 2026-11: the matrices of the RPUs of profile 5, which differ from those in the last
 * code of four coefficients.) */
#ifndef DVBRIDGE_IPT_H
#define DVBRIDGE_IPT_H

#define DVBRIDGE_IPT_YCC {8194, 799, 1681, 8194, -933, 1091, 8194, 267, -5545}
#define DVBRIDGE_IPT_OFFSETS {0u, 134217728u, 134217728u}
#define DVBRIDGE_IPT_LMS {17080, -348, -348, -348, 17080, -348, -348, -348, 17080}
/* the RGBtoLMS of BT.2020 (that of the RPUs of profiles 7 and 8) */
#define DVBRIDGE_LMS_2020 {7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962}

#endif
