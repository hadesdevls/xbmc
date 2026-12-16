/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <stdint.h>
#include <string>
#include <time.h>

class CDateTime;

int64_t CurrentHostCounter(void);
int64_t CurrentHostFrequency(void);

class CTimeUtils
{
public:
  
  /*!
   * @brief Update the time frame
   * @note Not threadsafe
   */
  static void UpdateFrameTime(bool flip);
  
  /*!
   * @brief Returns the frame time in MS
   * @note Not threadsafe
   */
  static unsigned int GetFrameTime();

  /*!
   * @brief The clock of the animations after a refresh, in ms. It goes on by the refreshes that
   * passed since the last update (the time between the two, in periods, rounded), with the fraction
   * of the period kept (16.67 ms at 60 Hz). It never goes back, and is kept within one period of
   * the time: a rate that differs a little from the one reported is made up for one period at a
   * time.
   * @param last The clock at the last update
   * @param lastNow The time of the last update
   * @param now The time of this update
   * @param period The refresh period
   * @return The clock after this update
   */
  static double NextFrameTime(double last, double lastNow, double now, double period);

  static CDateTime GetLocalTime(time_t time);
  
  /*!
   * @brief Returns a time string without seconds, i.e: HH:MM
   * @param hhmmss Time string in the format HH:MM:SS
  */
  static std::string WithoutSeconds(const std::string& hhmmss);

private:
  static unsigned int frameTime;
};

