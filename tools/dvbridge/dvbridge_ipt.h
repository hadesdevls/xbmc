/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the matrices of the IPT-PQ-c2 tunnel. Licensed players are reported to send Dolby Vision in
 * IPT-PQ-c2 whatever the profile (the TV-led output mode of Amlogic's licensed driver is "IPT
 * tunnel" for every source; captures of licensed Amlogic and MediaTek players carry IPT matrices in
 * their metadata). ETSI GS CCM 001 V1.1.1 allows it (6.2.2, table 6: signal_color_space 2) and gives
 * no matrices for it; these are the ones that the RPUs of profile 5 carry (as dovi_tool writes
 * them), in the units of the DM header: YCCtoRGB (IPT -> L'M'S', 13 fractional bits), its offsets
 * (28) and RGBtoLMS (the crosstalk of L, M and S, 14). The packer converts with their exact inverses
 * (dvbridge_source_to_ipt()), so a display decodes what was encoded. */
#ifndef DVBRIDGE_IPT_H
#define DVBRIDGE_IPT_H

#define DVBRIDGE_IPT_YCC {8192, 799, 1681, 8192, -933, 1091, 8192, 267, -5545}
#define DVBRIDGE_IPT_OFFSETS {0u, 134217728u, 134217728u}
#define DVBRIDGE_IPT_LMS {17081, -349, -349, -349, 17081, -349, -349, -349, 17081}
/* the RGBtoLMS of BT.2020 (that of the RPUs of profiles 7 and 8) */
#define DVBRIDGE_LMS_2020 {7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962}

#endif
