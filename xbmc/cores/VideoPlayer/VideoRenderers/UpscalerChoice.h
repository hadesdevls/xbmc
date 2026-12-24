/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file UpscalerChoice.h
 * \brief Hades: which upscaler draws a video, from the expert settings (Player > Videos):
 *        videoplayer.hadesupscalerhd for videos of 1080p and above, videoplayer.hadesupscalersd for
 *        smaller ones, videoplayer.hadesupscalerfast for videos above 30 frames per second (2.0), and
 *        videoplayer.hadesupscaleranime for animation (by its genres, or a folder of animation that
 *        videoplayer.hadesupscaleranimefolder names, 2.0); the last two have "same as the others", which leaves
 *        it to the first two. All are off by default ("Kodi's scaling", "same as the others"), and then
 *        nothing changes.
 *        The upscalers themselves are dvbridge_upscale.h. Pure rules, no Kodi state: CLinuxRendererGLES
 *        asks them with what the settings, the video and the screen say.
 */

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace KODI::UPSCALER
{

//! The value of videoplayer.hadesupscaleranime and videoplayer.hadesupscalerfast that leaves those videos
//! to the settings by size
constexpr int SAME_AS_OTHERS = -1;
//! The value of the settings that keeps Kodi's own scaling (DVBRIDGE_UPSCALE_OFF)
constexpr int OFF = 0;
//! The upscalers, as the settings and dvbridge_upscale.h number them (DVBRIDGE_UPSCALE_*)
constexpr int RAVU = 1;
constexpr int FSRCNNX8 = 2;
constexpr int FSRCNNX16 = 3;
constexpr int AIUPSCALE = 4; //!< AiUpscale Fast 2x Photo
constexpr int AIUPSCALE_LINEART = 5; //!< AiUpscale Fast 2x LineArt
//! ArtCNN C4F16, made for animation: a value of videoplayer.hadesupscaleranime alone
constexpr int ARTCNN = 6;
//! ACNet f8b8, made for animation: a value of videoplayer.hadesupscaleranime alone (2.0)
constexpr int ACNET = 7;

//! A picture at least this wide or tall is "1080p and above": a 1920x800 scope film is 1080p, as is a
//! 1440x1080 one (with some room for a few lines cropped by the encoder)
constexpr int HD_MIN_WIDTH = 1880;
constexpr int HD_MIN_HEIGHT = 1000;

//! A video above this rate is "above 30 frames per second" (48, 50, 59.94, 60...): one of 29.97 or 30 is not,
//! with room for a rate that a container gives a little high
constexpr float FAST_MIN_FPS = 31.0f;

//! What the three settings hold
struct Settings
{
  int hd = OFF;
  int sd = OFF;
  int anime = SAME_AS_OTHERS;
  int fast = SAME_AS_OTHERS;
};

//! (3.0) The four settings for a video, each with the value that value(id) says it has: the one that its picture
//! profile gives, else the one that is saved
template<typename Value>
Settings SettingsBy(const Value& value)
{
  return {value("videoplayer.hadesupscalerhd"), value("videoplayer.hadesupscalersd"),
          value("videoplayer.hadesupscaleranime"), value("videoplayer.hadesupscalerfast")};
}

//! Which setting decided
enum class From
{
  HD,
  SD,
  ANIME,
  FAST,
};

inline const char* FromName(From from)
{
  switch (from)
  {
    case From::HD:
      return "videoplayer.hadesupscalerhd, for videos of 1080p and above";
    case From::SD:
      return "videoplayer.hadesupscalersd, for videos smaller than 1080p";
    case From::ANIME:
      return "videoplayer.hadesupscaleranime, for animation";
    case From::FAST:
      return "videoplayer.hadesupscalerfast, for videos above 30 frames per second";
  }
  return "";
}

inline bool IsHd(int width, int height)
{
  return width >= HD_MIN_WIDTH || height >= HD_MIN_HEIGHT;
}

//! The method for a picture of that size (its own, in samples), animation or not, of that frame rate (0:
//! not known), and which setting said it. Animation first, then the rate, then the size: an anime of 60
//! frames per second keeps the choice for animation.
inline int Choose(const Settings& s, int width, int height, bool animation, float fps, From* from = nullptr)
{
  if (animation && s.anime != SAME_AS_OTHERS)
  {
    if (from)
      *from = From::ANIME;
    return s.anime;
  }
  if (fps > FAST_MIN_FPS && s.fast != SAME_AS_OTHERS)
  {
    if (from)
      *from = From::FAST;
    return s.fast;
  }
  const bool hd = IsHd(width, height);
  if (from)
    *from = hd ? From::HD : From::SD;
  return hd ? s.hd : s.sd;
}

//! (3.0) Whether a change of one of the settings can change the upscaler of a video: it is of the kind that the setting
//! is for, and none that goes before it has its own choice for it
inline bool IsFor(From which, const Settings& s, int width, int height, bool animation, float fps)
{
  if (which == From::ANIME)
    return animation;
  const bool fast = fps > FAST_MIN_FPS;
  if ((animation && s.anime != SAME_AS_OTHERS) || (which == From::FAST && !fast))
    return false;
  return which == From::FAST || ((!fast || s.fast == SAME_AS_OTHERS) && IsHd(width, height) == (which == From::HD));
}

//! (2.0) The size a video is drawn at, for the choice of its upscaler (ShadersRun(); CLinuxRendererGLES, from
//! ManageRenderArea()): the largest size drawn in the last HOLD_MS. The GUI can draw a video at two sizes in each frame
//! (a skin's video window in a dialog over the video in full screen). The player asks for the choice with each
//! picture: one that followed whichever size was drawn last would set the renderer up again, picture after picture,
//! and leave the video in full screen without its upscaler while the dialog is open. A size drawn in every frame
//! holds; a larger one no longer drawn gives way HOLD_MS after it last was; a larger one is taken at once. Drawn()
//! and the reads may come from two threads (the render thread, and the player's when the renderer is configured).
class CDrawnSize
{
public:
  static constexpr int64_t HOLD_MS = 500;

  //! A draw at that size, at that time (milliseconds of a steady clock)
  void Drawn(float width, float height, int64_t nowMs)
  {
    std::unique_lock lock(m_lock);
    const bool same = width == m_width && height == m_height;
    if (same || width * height > m_width * m_height || nowMs - m_atMs > HOLD_MS)
    {
      m_width = width;
      m_height = height;
      m_atMs = nowMs;
    }
  }
  float Width() const
  {
    std::unique_lock lock(m_lock);
    return m_width;
  }
  float Height() const
  {
    std::unique_lock lock(m_lock);
    return m_height;
  }

private:
  mutable std::mutex m_lock;
  float m_width = 0.0f;
  float m_height = 0.0f;
  int64_t m_atMs = 0;
};

//! Whether two sets of the settings are the same
inline bool SameSettings(const Settings& a, const Settings& b)
{
  return a.hd == b.hd && a.sd == b.sd && a.anime == b.anime && a.fast == b.fast;
}

//! (2.0) A change of the settings while a video plays whose upscaler is handed over without setting its output up
//! again (native Dolby Vision: CLinuxRendererGLES::FollowNativeUpscaler()): the upscaler that the settings now give
//! the video, or -1 where nothing is to be handed over. Nothing where no setting changed: a change of anything else
//! while it plays (its rate, the place on the screen, a failure) is no change of its upscaler. Nothing where the
//! settings now give it the upscaler that it was given (given, with the settings before). Else what Choose() gives it
//! with the settings now (as a configuration now would: its size, animation or not, its rate), and which setting gave
//! it.
inline int ChangedForVideo(const Settings& before,
                           int given,
                           const Settings& now,
                           int width,
                           int height,
                           bool animation,
                           float fps,
                           From* from = nullptr)
{
  if (SameSettings(before, now))
    return -1;
  From f = From::HD;
  const int method = Choose(now, width, height, animation, fps, &f);
  if (method == given)
    return -1;
  if (from)
    *from = f;
  return method;
}

//! Whether the shaders of the upscaler run for a picture of that size drawn at that size: their own
//! conditions (the //!WHEN lines of their files, which libplacebo evaluates), in width and in height.
//! RAVU: the luma less than 0.707106 of the output (drawn more than 1.414 times its size); FSRCNNX:
//! the output more than 1.3 times the luma; AiUpscale: more than 1.4 times; ArtCNN: more than 1.3 times; ACNet: more
//! than 1.2 times. Where they would not run, the picture keeps Kodi's way.
inline bool ShadersRun(int method, float width, float height, float dstWidth, float dstHeight)
{
  if (!(width > 0 && height > 0 && dstWidth > 0 && dstHeight > 0))
    return false;
  switch (method)
  {
    case RAVU:
      return width / dstWidth < 0.707106f && height / dstHeight < 0.707106f;
    case FSRCNNX8:
    case FSRCNNX16:
    case ARTCNN:
      return dstWidth / width > 1.3f && dstHeight / height > 1.3f;
    case AIUPSCALE:
    case AIUPSCALE_LINEART:
      return dstWidth / width > 1.4f && dstHeight / height > 1.4f;
    case ACNET:
      return dstWidth / width > 1.2f && dstHeight / height > 1.2f;
    default:
      return false;
  }
}

//! Why a picture is not drawn with the upscaler at that size (for the log)
constexpr const char* NOT_LARGE_ENOUGH =
    "the picture is not drawn large enough for the upscaler's shaders to run (more than 1.41 times "
    "its size in width and height for RAVU, 1.3 times for FSRCNNX and ArtCNN, 1.4 times for AiUpscale, 1.2 times "
    "for ACNet)";

//! The pictures in a row that cost the GPU far more than a refresh with the upscaler: whether it cannot keep up is
//! known from them, without the average of 10 s (CWinSystemGbmGLESContext::UpscaleStatsLog()), in which the video
//! loses pictures. The evidence is time in which the GPU worked, not time that passed: a pause adds none, one long
//! start is no run, and a GPU that was idle has raised its clocks well before the end of it. A picture below PERIODS
//! begins again: what is not that clear is left to the average.
struct SlowRun
{
  static constexpr double PERIODS = 1.5; //!< of a refresh, for a picture to count
  static constexpr double GPU_MS = 2000.0;
  static constexpr unsigned int PICTURES = 8;

  unsigned int pictures = 0;
  double gpuMs = 0.0;

  //! A picture drawn with the upscaler took ms of the GPU, at that refresh period (0: not known)
  void Add(double ms, double periodMs)
  {
    if (periodMs > 0.0 && ms >= PERIODS * periodMs)
    {
      ++pictures;
      gpuMs += ms;
    }
    else
      *this = {};
  }
  bool TooSlow() const { return pictures >= PICTURES && gpuMs >= GPU_MS; }
};

//! The most that a picture drawn with the upscaler may take on average of a refresh: over it, the upscaler goes
constexpr double LIMIT = 0.85;

//! Pictures drawn with the upscaler, by PICTURES of them (2 s of film): what a higher clock of the GPU is judged by
//! where the upscaler waits for it (GPUPOWER::CClockRaise): its average of 10 s comes too late for a try of 12 s
struct PaceRun
{
  static constexpr unsigned int PICTURES = 48;

  unsigned int pictures = 0;
  unsigned int over = 0;
  double gpuMs = 0.0;
  double lateBefore = 1.0; //!< the part of the last PICTURES that took more than LIMIT (none yet: all of them)

  //! \return whether they are all there with this one (then Next())
  bool Add(double ms, double periodMs)
  {
    ++pictures;
    over += periodMs > 0.0 && ms > LIMIT * periodMs ? 1 : 0;
    gpuMs += ms;
    return pictures >= PICTURES;
  }
  double Average() const { return pictures ? gpuMs / pictures : 0.0; }
  double Late() const { return pictures ? static_cast<double>(over) / pictures : 0.0; }
  void Next()
  {
    const double late = Late();
    *this = {};
    lateBefore = late;
  }
};

namespace DETAIL
{
inline std::string Lower(const std::string& text)
{
  std::string out = text;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}
} // namespace DETAIL

//! Whether a video is animation by its genres, as the library or the add-on that plays it gives them
//! (TMDb's "Animation" in the languages Kodi's scrapers use, and "Anime"). A genre is compared whole,
//! without case for the Latin ones.
inline bool IsAnimation(const std::vector<std::string>& genres)
{
  static const char* const names[] = {
      "animation",  "anime",     "animación", "animacion",  "animação",  "animacao",
      "animazione", "animatie",  "animacja",  "animace",    "animasyon", "animaatio",
      "animering",  "animasjon", "анимация",  "мультфильм", "アニメ",    "アニメーション",
      "动画",       "動畫",      "애니메이션"};
  for (const auto& genre : genres)
  {
    // (spaces around a genre, as some add-ons give them)
    const auto first = genre.find_first_not_of(" \t");
    const auto last = genre.find_last_not_of(" \t");
    if (first == std::string::npos)
      continue;
    const std::string g = DETAIL::Lower(genre.substr(first, last - first + 1));
    for (const char* name : names)
      if (g == name)
        return true;
  }
  return false;
}

//! Whether a video is in a folder or in a folder of it, by their paths as Kodi gives them (the folder as the
//! folder browser of the settings gives it, with its separator at the end or without). Compared whole, folder
//! by folder and with case: "/media/Anime" holds "/media/Anime/Show/1.mkv", not "/media/Anime 2/1.mkv". An
//! empty folder holds nothing.
inline bool InFolder(const std::string& path, const std::string& folder)
{
  if (folder.empty() || path.empty())
    return false;
  std::string f = folder;
  if (f.back() != '/' && f.back() != '\\')
    f += '/';
  return path.size() > f.size() && path.compare(0, f.size(), f) == 0;
}

//! The file that plays is animation, by its genres or the folder of animation (CVideoPlayer::OpenFile(),
//! IsAnimation(), InFolder()); any thread
inline std::atomic<bool>& PlayingAnimation()
{
  static std::atomic<bool> playing{false};
  return playing;
}

} // namespace KODI::UPSCALER
