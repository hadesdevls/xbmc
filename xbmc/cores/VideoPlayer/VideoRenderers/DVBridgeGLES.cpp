/*
 *  From the Dolby Vision output of CroqueMr's Dolby Vision fork of LibreELEC (kodi-9990-native-dv),
 *  whose author offers his original contributions under GPL-2.0-or-later
 *  (CB1/docs/GPL2-MIGRATION.md and ADAPTER-MIGRATION.md of github.com/CroqueMr/libreelec-x86-DV).
 *  Changes: Copyright (C) 2026 Hades.
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "DVBridgeGLES.h"

#include "DVBlackStep.h"

#include "DVBridgeLayers.h"
#include "DVBridgeShaders.h"
#include "DVMmrTableChoice.h"
#include "DVShaderCacheKey.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/HadesPlayerInfo.h"
#include "utils/MemUtils.h"
#include "utils/SystemInfo.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
extern "C"
{
#include <libavutil/dovi_meta.h>
#include "dvbridge_cache.h"
#include "dvbridge_eos.h"
#include "dvbridge_graphics.h"
#include "dvbridge_hdr10plus.h"
#include "dvbridge_placebo.h"
#include <libavutil/hwcontext.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
}

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <limits>

// (every extension block of an RPU has its place in a PresentedDetail)
static_assert(AV_DOVI_MAX_EXT_BLOCKS <= CDVBridgeGLES::PresentedDetail::MAX_BLOCKS);
static_assert(AV_DOVI_MAX_EXT_BLOCKS <= CDVBridgeGLES::LevelDetail::MAX);

void CDVBridgeGLES::LevelDetail::Read(const AVDOVIMetadata* parsed)
{
  *this = {};
  if (!parsed)
    return;
  for (int i = 0; i < parsed->num_ext_blocks; ++i)
  {
    const AVDOVIDmData* ext = av_dovi_get_ext(parsed, i);
    if (count < MAX)
      levels[count++] = ext->level;
    switch (ext->level)
    {
      case 3:
        l3 = true;
        l3Offsets[0] = static_cast<int>(ext->l3.min_pq_offset) - 2048;
        l3Offsets[1] = static_cast<int>(ext->l3.avg_pq_offset) - 2048;
        l3Offsets[2] = static_cast<int>(ext->l3.max_pq_offset) - 2048;
        break;
      case 4:
        l4 = true;
        l4Anchor = ext->l4.anchor_pq;
        l4Power = ext->l4.anchor_power;
        break;
      case 8:
        if (l8Count < std::size(l8Ids))
          l8Ids[l8Count++] = ext->l8.target_display_index;
        break;
      case 9:
      {
        l9 = true;
        l9Index = ext->l9.source_primary_index;
        const auto& p = ext->l9.source_display_primaries.prim;
        const std::string name = KODI::UTILS::PLAYERINFO::PrimariesName(
            av_q2d(p.r.x), av_q2d(p.r.y), av_q2d(p.g.x), av_q2d(p.g.y), av_q2d(p.b.x),
            av_q2d(p.b.y));
        std::snprintf(l9Primaries, sizeof(l9Primaries), "%s", name.c_str());
        break;
      }
      case 10:
        if (l10Count < std::size(l10Ids))
        {
          l10Ids[l10Count] = ext->l10.target_display_index;
          l10MaxPq[l10Count] = ext->l10.target_max_pq;
          ++l10Count;
        }
        break;
      case 11:
        l11 = true;
        l11Type = ext->l11.content_type;
        l11White = ext->l11.whitepoint;
        l11Reference = ext->l11.reference_mode_flag;
        break;
      case 254:
        l254 = true;
        l254Mode = ext->l254.dm_mode;
        l254Version = ext->l254.dm_version_index;
        break;
      case 255:
        l255 = true;
        l255Mode = ext->l255.dm_run_mode;
        l255Version = ext->l255.dm_run_version;
        break;
      default:
        break;
    }
  }
  // the composer: how the picture of the base layer is built up to Dolby Vision
  const AVDOVIRpuDataHeader* header = av_dovi_get_header(parsed);
  const AVDOVIDataMapping* mapping = av_dovi_get_mapping(parsed);
  composer = true;
  blBits = header->bl_bit_depth;
  elBits = header->el_bit_depth;
  vdrBits = header->vdr_bit_depth;
  for (int c = 0; c < 3; ++c)
    for (int piece = 0; piece + 1 < mapping->curves[c].num_pivots && piece < AV_DOVI_MAX_PIECES;
         ++piece)
      curve[c] |= mapping->curves[c].mapping_idc[piece] == AV_DOVI_MAPPING_MMR ? 2u : 1u;
  nlq = mapping->nlq_method_idc != AV_DOVI_NLQ_NONE && !header->disable_residual_flag;
}

namespace
{
// A line of shader source, which libplacebo logs line by line ("[ 12] ...") after a shader that
// failed to compile.
bool IsShaderSourceLine(std::string_view text)
{
  if (text.size() < 4 || text.front() != '[')
    return false;
  const size_t close = text.find("] ");
  if (close == std::string_view::npos || close < 2 || text[close - 1] < '0' || text[close - 1] > '9')
    return false;
  return std::all_of(text.begin() + 1, text.begin() + close,
                     [](char c) { return c == ' ' || (c >= '0' && c <= '9'); });
}

// libplacebo says why a GPU object or a render failed, where Kodi's own log only says that the
// render was rejected. Bounded for each renderer (priv is its counter): the first 64 messages,
// then one in 1000, since a failing frame repeats the same messages. The source of a shader that
// failed goes to the debug log and is not counted. Nothing may unwind through libplacebo's C code.
void LogPlacebo(void* priv, pl_log_level level, const char* msg)
{
  try
  {
    const std::string_view text = std::string_view(msg ? msg : "").substr(0, 512);
    if (IsShaderSourceLine(text))
    {
      CLog::Log(LOGDEBUG, "DVBridge libplacebo: {}", text);
      return;
    }
    const unsigned int n = ++*static_cast<std::atomic<unsigned int>*>(priv);
    if (n > 64 && n % 1000 != 0)
      return;
    CLog::Log(level <= PL_LOG_ERR ? LOGERROR : LOGWARNING, "DVBridge libplacebo: {}{}", text,
              n == 64 ? " (further messages: one in 1000)" : "");
  }
  catch (...)
  {
  }
}

// Hades: the GL state that Kodi's own drawing goes on with when a picture is reconstructed in
// the middle of its frame, as it is for output as HDR10 (the GUI is drawn over the video
// afterwards, with client-side vertex arrays and the viewport of the window). libplacebo leaves
// its own state, when it is set up and when it draws. Put back when this goes out of scope
// (dvbridge_gl_state: what is kept is listed there, and tested with the engine).
class CKeptGLState
{
public:
  CKeptGLState() { dvbridge_gl_state_save(&m_state); }
  ~CKeptGLState() { dvbridge_gl_state_restore(&m_state); }
  CKeptGLState(const CKeptGLState&) = delete;
  CKeptGLState& operator=(const CKeptGLState&) = delete;

private:
  dvbridge_gl_state m_state{};
};

bool SameView(const dvbridge_view& a, const dvbridge_view& b)
{
  return a.src_x0 == b.src_x0 && a.src_y0 == b.src_y0 && a.src_x1 == b.src_x1 &&
         a.src_y1 == b.src_y1 && a.dst_x == b.dst_x && a.dst_y == b.dst_y &&
         a.dst_width == b.dst_width && a.dst_height == b.dst_height;
}

// Hades: what the Dolby Vision metadata of a picture says of its stream, for the log. What the
// display is sent depends on it, and a stream whose picture comes out wrong can be told from one
// that plays right by it. Only for metadata that the renderer has checked (offsets and the
// bounds of its extension blocks).
std::string DescribeMetadata(const void* metadata)
{
  const auto* parsed = static_cast<const AVDOVIMetadata*>(metadata);
  const AVDOVIRpuDataHeader* header = av_dovi_get_header(parsed);
  const AVDOVIColorMetadata* color = av_dovi_get_color(parsed);
  std::string levels;
  for (int i = 0; i < parsed->num_ext_blocks; ++i)
  {
    if (!levels.empty())
      levels += ' ';
    levels += std::to_string(static_cast<unsigned int>(av_dovi_get_ext(parsed, i)->level));
  }
  return StringUtils::Format(
      "RPU profile {} level {}, base layer {} bits {} range, enhancement layer {} bits, "
      "reconstruction {} bits, residual {}; metadata id {}, signal: EOTF {}, {} bits, colour "
      "space {}, chroma {}, range {}, source {} to {} (PQ); extension levels: {}",
      static_cast<unsigned int>(header->vdr_rpu_profile),
      static_cast<unsigned int>(header->vdr_rpu_level),
      static_cast<unsigned int>(header->bl_bit_depth),
      header->bl_video_full_range_flag ? "full" : "limited",
      static_cast<unsigned int>(header->el_bit_depth),
      static_cast<unsigned int>(header->vdr_bit_depth),
      header->disable_residual_flag ? "off" : "on",
      static_cast<unsigned int>(color->dm_metadata_id),
      static_cast<unsigned int>(color->signal_eotf),
      static_cast<unsigned int>(color->signal_bit_depth),
      static_cast<unsigned int>(color->signal_color_space),
      static_cast<unsigned int>(color->signal_chroma_format),
      static_cast<unsigned int>(color->signal_full_range_flag),
      static_cast<unsigned int>(color->source_min_pq),
      static_cast<unsigned int>(color->source_max_pq), levels.empty() ? "none" : levels);
}

// Hades: the size of the enhancement layer of a picture beside that of its base, for the first
// picture's line in the log (an idea from CroqueMr's build): a dual-layer stream has its layer at
// the size of the base (a 1080p base) or at half of it in each dimension (1920x1080 under
// 3840x2160), and a layer of another size is said to be one. Nothing without a layer (width 0).
std::string DescribeLayerSize(int baseWidth, int baseHeight, int width, int height)
{
  if (width <= 0 || height <= 0)
    return {};
  const char* relation =
      width == baseWidth && height == baseHeight ? "1:1, the size of the base"
      : 2 * width == baseWidth && 2 * height == baseHeight
          ? "2:1, half the base in each dimension"
          : "sizes that do not match: neither that of the base nor half of it";
  return StringUtils::Format(", enhancement layer {}x{} ({})", width, height, relation);
}

// Hades: the GPU programs that libplacebo makes, kept from one session to the next (see
// dvbridge_cache.h). Each program of a video is linked when it is first drawn, and a new one at
// any frame that needs another (an enhancement layer, the bars written first, a frame with GUI
// elements, the other way of drawing): at the start of every video, and in the middle of some.
// A program that the driver gives back as a binary is taken from here the next time, and linked
// from that. One cache for each GPU, driver and build (the GL strings, which with Mesa carry its
// version and the kernel's, and libplacebo's version; not the version of the system, see
// DVShaderCacheKey.h): each in a file of its own under Kodi's temporary folder, of which the four
// written last are kept, for a disk that is started on more than one computer. A cache is never
// freed: a pl_gpu that
// was given one may use it until it goes.
constexpr size_t SHADER_CACHE_BYTES = 32 * 1024 * 1024;
constexpr size_t SHADER_CACHE_FILES = 4;
constexpr const char* SHADER_CACHE_FOLDER = "special://temp/dvbridge/";
constexpr const char* SHADER_CACHE_SUFFIX = ".plcache";

struct ShaderCache
{
  std::string path;
  dvbridge_shader_cache* cache = nullptr;
  bool failed = false; //!< writing it failed, which was logged
};

// (made once and never destroyed, so that a bridge that goes after the static objects of the
// process finds them)
std::mutex& ShaderCacheLock()
{
  static auto* lock = new std::mutex();
  return *lock;
}

std::vector<ShaderCache>& ShaderCaches()
{
  static auto* caches = new std::vector<ShaderCache>();
  return *caches;
}

std::string GLText(GLenum name)
{
  const GLubyte* value = glGetString(name);
  return value ? reinterpret_cast<const char*>(value) : "";
}

// The cache for the GPU, driver and build of the current GL context; nullptr when that cannot be
// told (no GL strings) or there is no memory for it.
pl_cache OpenShaderCache()
{
  const std::string renderer = GLText(GL_RENDERER);
  if (renderer.empty())
    return nullptr;
  const std::string identity = KODI::DVBRIDGE::ShaderCacheIdentity(
      GLText(GL_VENDOR), renderer, GLText(GL_VERSION), pl_version());
  const std::string folder = CSpecialProtocol::TranslatePath(SHADER_CACHE_FOLDER);
  const std::string path =
      folder + StringUtils::Format("shaders-{:016x}{}", KODI::DVBRIDGE::ShaderCacheKey(identity),
                                   SHADER_CACHE_SUFFIX);
  std::lock_guard lock(ShaderCacheLock());
  for (const auto& known : ShaderCaches())
    if (known.path == path)
      return dvbridge_shader_cache_get(known.cache);
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  // what a write that did not end left (a write goes to a file of its own, renamed when whole)
  for (auto entry = std::filesystem::directory_iterator(folder, error);
       !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
  {
    std::error_code ignored;
    if (entry->path().extension() == ".tmp")
      std::filesystem::remove(entry->path(), ignored);
  }
  dvbridge_shader_cache* cache = dvbridge_shader_cache_open(path.c_str(), SHADER_CACHE_BYTES, nullptr);
  if (!cache)
    return nullptr;
  ShaderCaches().push_back({path, cache, false});
  int entries = 0;
  size_t bytes = 0;
  dvbridge_shader_cache_size(cache, &entries, &bytes);
  CLog::Log(LOGINFO,
            "DVBridge: GPU programs of earlier sessions with this GPU, driver and build: {} taken "
            "from {} ({} KiB)",
            dvbridge_shader_cache_loaded(cache), path, bytes / 1024);
  return dvbridge_shader_cache_get(cache);
}

// The files of the most recently written caches are kept, the others deleted
void PruneShaderCaches(const std::string& folder)
{
  std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
  std::error_code error;
  for (auto entry = std::filesystem::directory_iterator(folder, error);
       !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
  {
    std::error_code ignored;
    if (entry->path().extension() == SHADER_CACHE_SUFFIX)
      files.emplace_back(entry->last_write_time(ignored), entry->path());
  }
  if (files.size() <= SHADER_CACHE_FILES)
    return;
  std::sort(files.begin(), files.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  for (size_t n = SHADER_CACHE_FILES; n < files.size(); ++n)
  {
    std::error_code ignored;
    std::filesystem::remove(files[n].second, ignored);
  }
}
} // namespace

CDVBridgeGLES::~CDVBridgeGLES()
{
  CDVPlaybackInfo::presented.store(0);
  if (m_gl)
    TakeStaleGLErrors("the bridge is destroyed");
  SaveShaderCache();
  LogLayerCache();
  dvbridge_verifier_destroy(m_verifier);
  dvbridge_dmabuf_cache_destroy(m_layerCache);
  glDeleteFramebuffers(1, &m_framebuffer);
  dvbridge_gl_packer_destroy(m_packer);
  dvbridge_gl_copier_destroy(m_copier);
  dvbridge_gl_eos_destroy(m_eos);
  // Hades: the renderers of the pictures drawn aside for the video analyser, then the bridge's own
  DropAside();
  dvbridge_renderer_destroy(m_renderer);
  // Hades: the upscaler's shaders, of this GPU (after the renderer that drew with them)
  dvbridge_upscale_free(&m_upscaler);
  av_free(m_graphics);
  ForgetOutputs();
  if (m_gl)
    pl_tex_destroy(m_gl->gpu, &m_scanout);
  pl_opengl_destroy(&m_gl);
  pl_log_destroy(&m_log);
}

void CDVBridgeGLES::UseShaderCache()
{
  if (const pl_cache cache = OpenShaderCache())
  {
    pl_gpu_set_cache(m_gl->gpu, cache);
    m_shaderCache = cache;
  }
}

void CDVBridgeGLES::SaveShaderCache()
{
  // At the end of native output, and of a bridge: not while a video plays. Rarely anything:
  // only what was linked since the file was read or written.
  std::lock_guard lock(ShaderCacheLock());
  bool written = false;
  for (auto& known : ShaderCaches())
  {
    const int saved = dvbridge_shader_cache_save(known.cache);
    if (saved > 0)
    {
      int entries = 0;
      size_t bytes = 0;
      dvbridge_shader_cache_size(known.cache, &entries, &bytes);
      CLog::Log(LOGINFO, "DVBridge: {} GPU programs kept for the next sessions in {} ({} KiB)",
                entries, known.path, bytes / 1024);
      known.failed = false;
      written = true;
    }
    else if (saved < 0 && !known.failed)
    {
      known.failed = true;
      CLog::Log(LOGWARNING, "DVBridge: the GPU programs could not be kept in {}", known.path);
    }
  }
  if (written)
    PruneShaderCaches(CSpecialProtocol::TranslatePath(SHADER_CACHE_FOLDER));
}

void CDVBridgeGLES::LogLayerCache()
{
  unsigned long reused = 0, made = 0;
  dvbridge_dmabuf_cache_counts(m_layerCache, &reused, &made);
  if (reused == m_layerCacheLogged[0] && made == m_layerCacheLogged[1])
    return;
  CLog::Log(LOGINFO,
            "DVBridge: enhancement pictures imported: {} with the images of their surface kept "
            "from an earlier one, {} with new images",
            reused - m_layerCacheLogged[0], made - m_layerCacheLogged[1]);
  m_layerCacheLogged[0] = reused;
  m_layerCacheLogged[1] = made;
}

void CDVBridgeGLES::UpdateScanout()
{
  if (!m_gl)
    return;
  // As in Initialize(): an 8-bit RGB window without multisampling or sRGB encoding, which the
  // transport bytes go into as they are written.
  GLint draw, read, red, green, blue, alpha, samples, encoding, type;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glGetIntegerv(GL_RED_BITS, &red);
  glGetIntegerv(GL_GREEN_BITS, &green);
  glGetIntegerv(GL_BLUE_BITS, &blue);
  glGetIntegerv(GL_ALPHA_BITS, &alpha);
  glGetIntegerv(GL_SAMPLES, &samples);
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK,
      GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK,
      GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
  // (Hades: nor one of 1920x1080, whose frames are never drawn directly: SetRaster())
  const bool usable = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                      red == 8 && green == 8 && blue == 8 && samples <= 1 &&
                      encoding == GL_LINEAR && !m_raster1080;
  // What libplacebo took of the window when it was wrapped (gl_fb_query(): the type and the depth
  // of each component, the components without bits left out)
  bool same = false;
  if (m_scanout && usable)
  {
    const pl_fmt format = m_scanout->params.format;
    same = format && format->type == (type == GL_UNSIGNED_NORMALIZED ? PL_FMT_UNORM : PL_FMT_UNKNOWN) &&
           format->component_depth[0] == red && format->component_depth[1] == green &&
           format->component_depth[2] == blue && format->num_components == (alpha ? 4 : 3) &&
           (!alpha || format->component_depth[3] == alpha);
  }
  if (!same)
  {
    // Hades: the renderer no longer takes it for the window (another object may take its address)
    dvbridge_render_set_window(m_renderer, nullptr);
    pl_tex_destroy(m_gl->gpu, &m_scanout);
    if (usable)
    {
      // (libplacebo would take an error that is not its own as its failure)
      TakeStaleGLErrors("the window is wrapped again");
      pl_opengl_wrap_params output{};
      output.width = 3840;
      output.height = 2160;
      m_scanout = pl_opengl_wrap(m_gl->gpu, &output);
      // Hades: the default framebuffer, which the packer of the source transport draws into as
      // framebuffer 0 (it is not a texture to unwrap)
      dvbridge_render_set_window(m_renderer, m_scanout);
    }
    CLog::Log(LOGDEBUG, "DVBridge: the window was looked at again: packed_scanout={} rgb_bits={}/{}/{}/{} "
                        "samples={} linear_encoding={}",
              m_scanout != nullptr, red, green, blue, alpha, samples, encoding == GL_LINEAR);
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
}

void CDVBridgeGLES::TakeStaleGLErrors(const char* before)
{
  // libplacebo reads glGetError() after its own calls and takes whatever it finds as its own
  // failure: a texture, a pass or a buffer that it makes is then not made, and its log blames
  // itself ("pl_gpu_create_gl: OpenGL error", "gl_tex_destroy: OpenGL error"). The bridge's own C
  // code clears them before its GL work (dvbridge_render_rgb()); this does it where libplacebo
  // runs from here, and says in the log whose they were. Bounded: glGetError() returns each
  // recorded error flag once, but a lost context can keep returning one.
  GLenum first = GL_NO_ERROR;
  unsigned int count = 0;
  while (count < 16)
  {
    const GLenum error = glGetError();
    if (error == GL_NO_ERROR)
      break;
    if (!count)
      first = error;
    ++count;
  }
  if (!count)
    return;
  // the first eight times, then one in 1000
  if (++m_staleGLErrors <= 8 || m_staleGLErrors % 1000 == 0)
    CLog::Log(LOGINFO,
              "DVBridge: {} OpenGL error{} that earlier drawing left in the context, taken before "
              "{} (the first: 0x{:04x}){}",
              count, count == 1 ? "" : "s", before, static_cast<unsigned int>(first),
              m_staleGLErrors == 8 ? "; from now on one time in 1000 is logged" : "");
}

namespace
{
// Hades: what CDVBridgeGLES::LogWhy() says of a frame that was not drawn, by the way it was drawn
constexpr const char* NOT_SENT = "the Dolby Vision metadata of a frame cannot be sent natively";
constexpr const char* NOT_DRAWN = "a Dolby Vision frame could not be drawn";
constexpr const char* NOT_CONVERTED = "a Dolby Vision frame could not be converted for output";
//! Hades: what of a frame's metadata is left out of what the display is sent, and why (once each in a stream)
constexpr const char* SENT_IN_PART = "the Dolby Vision metadata of a frame are sent in part";
constexpr const char* NOT_MAPPED = "an HDR10 or HLG picture could not be mapped for output";
} // namespace

bool CDVBridgeGLES::Fail(const char* stage)
{
  m_lastFailure = stage ? stage : "";
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (m_failures.Record(now))
    CLog::Log(LOGERROR, "DVBridge: render rejected stage={} failures={}", stage, m_failures.Count());
  return false;
}

bool CDVBridgeGLES::Initialize(bool allowSoftware)
{
  if (m_gl)
    return m_renderer && m_packer;
  pl_opengl_params params{};
  params.get_proc_addr = reinterpret_cast<pl_voidfunc_t (*)(const char*)>(eglGetProcAddress);
  params.egl_display = eglGetCurrentDisplay();
  params.egl_context = eglGetCurrentContext();
  params.allow_software = allowSoftware;
  // Hades: the GPU time of each pass, to say on any GPU what each part of a frame costs (the System
  // page of the player information, the line of every 10 s in kodi.log, and so a diagnostic report).
  // libplacebo times its passes on OpenGL ES only where it is made so (libplacebo-9944), and a pass
  // that is timed begins and ends a timer query: one frame in PASS_SAMPLE_EVERY is (SamplePasses(),
  // libplacebo-9947), and the others begin none. Every frame where advancedsettings.xml asks for it:
  // <video><dvpasstimes>true</dvpasstimes></video>
  const auto component = CServiceBroker::GetSettingsComponent();
  const bool everyFrame = component && component->GetAdvancedSettings()->m_videoDVPassTimes;
  params.gles_timer_queries = true;
  if (params.egl_context == EGL_NO_CONTEXT)
    return Fail("egl-context");
  if (!m_log)
  {
    pl_log_params logging{};
    logging.log_cb = LogPlacebo;
    logging.log_priv = &m_logMessages;
    logging.log_level = PL_LOG_WARN;
    m_log = pl_log_create(PL_API_VER, &logging);
  }
  TakeStaleGLErrors("libplacebo is set up");
  m_gl = pl_opengl_create(m_log, &params);
  if (!m_gl)
    return Fail("libplacebo-opengl");
  UseShaderCache();
  // GUI alpha blending takes place in the 32F PQ target, before transport packing.
  if (!pl_opengl_has_ext(m_gl, "GL_EXT_float_blend") ||
      !pl_opengl_has_ext(m_gl, "GL_OES_texture_float_linear"))
    return Fail("float-blend-or-float-linear-capability");
  m_renderer = dvbridge_renderer_create(m_gl->gpu, m_log);
  // Hades: before the mapping of Low-Latency is set, below (it makes its gamut table ahead)
  UseGamutAheadSetting();
  if (m_renderer)
    TimePasses(everyFrame);
  // Hades: the last steps of the colour, where any is set (SetLuts(); Low-Latency only)
  if (m_renderer)
  {
    dvbridge_render_set_luts(m_renderer, &m_luts);
    dvbridge_render_set_lut_half(m_renderer, m_lutHalf);
  }
  // To measure on hardware what it saves, advancedsettings.xml can turn off the writing of the
  // bars before the reconstruction: <video><dvearlymask>false</dvearlymask></video>
  if (const auto settings = CServiceBroker::GetSettingsComponent();
      settings && !settings->GetAdvancedSettings()->m_videoDVEarlyMask)
  {
    dvbridge_render_allow_early_mask(m_renderer, false);
    CLog::Log(LOGINFO, "DVBridge: the area outside the active picture is written after the "
                       "reconstruction, as advancedsettings.xml asks (dvearlymask)");
  }
  // Hades: the GUI cache of the source transport: the packed bytes of the GUI where it is opaque and
  // did not change are copied from the frame that packed them, not converted again (the same bytes;
  // dvbridge_source.h). advancedsettings.xml can turn it off, to measure what it saves:
  // <video><dvguicache>false</dvguicache></video>; and <dvguicachecheck>true</dvguicachecheck>
  // packs the tiles copied again on those frames and compares them, with a line every 240 frames
  {
    const auto settings = CServiceBroker::GetSettingsComponent();
    const bool guiCache = !settings || settings->GetAdvancedSettings()->m_videoDVGuiCache;
    m_guiCacheCheck = guiCache && settings && settings->GetAdvancedSettings()->m_videoDVGuiCacheCheck;
    dvbridge_render_use_gui_cache(m_renderer, guiCache);
    dvbridge_render_gui_cache_check(m_renderer, m_guiCacheCheck);
    if (!guiCache)
      CLog::Log(LOGINFO, "DVBridge: the GUI is converted again at every frame, as advancedsettings.xml "
                         "asks (dvguicache)");
    else if (!dvbridge_render_gui_cache_usable(m_renderer))
      CLog::Log(LOGWARNING, "DVBridge: the GUI cache could not be made on this GPU: the GUI is "
                            "converted again at every frame (the same bytes, more GPU time)");
    else if (m_guiCacheCheck)
      CLog::Log(LOGINFO, "DVBridge: the GUI cache is checked, as advancedsettings.xml asks "
                         "(dvguicachecheck): the tiles copied are packed again and compared");
  }
  // Hades: a frame with something drawn over it that draws the picture of the frame before it
  // again, the same way (a pause with the OSD over it), takes what that frame made of the picture
  // instead of composing and converting it again (the same bytes; dvbridge_render_allow_reuse()).
  // advancedsettings.xml can turn it off, to measure what it saves:
  // <video><dvreuse>false</dvreuse></video>
  {
    const auto settings = CServiceBroker::GetSettingsComponent();
    const bool reuse = !settings || settings->GetAdvancedSettings()->m_videoDVReuse;
    dvbridge_render_allow_reuse(m_renderer, reuse);
    if (!reuse)
      CLog::Log(LOGINFO, "DVBridge: a picture drawn again with something over it is composed and "
                         "converted again at every frame, as advancedsettings.xml asks (dvreuse)");
  }
  // Hades: the rows of 4:2:2 chroma of the source transport by a compute shader that reads the rows
  // of 4:2:0 of a tile once, where the GL makes it (OpenGL ES 3.1; the same bytes, fewer texture
  // fetches, the technique of YBLOD's pack), or by the fragment pass where that is the lighter one
  // with this GPU's driver (DVMmrTableChoice.h: radeonsi and iris). advancedsettings.xml can ask for
  // either, to measure them (the GPU time of "DV rows" with dvpasstimes):
  // <video><dvcomputerows>false</dvcomputerows></video>, or true
  {
    const auto settings = CServiceBroker::GetSettingsComponent();
    const bool computeRows = !settings || settings->GetAdvancedSettings()->m_videoDVComputeRows;
    dvbridge_render_use_compute_rows(m_renderer, computeRows);
    const bool fragmentRows = KODI::DVBRIDGE::MMR_TABLE::FragmentRows(
        settings && settings->GetAdvancedSettings()->m_videoDVComputeRowsAsked, computeRows,
        GLText(GL_VENDOR), GLText(GL_RENDERER));
    dvbridge_render_use_fragment_rows(m_renderer, fragmentRows);
    if (fragmentRows && computeRows)
      CLog::Log(LOGINFO,
                "DVBridge: the rows of 4:2:2 chroma are made by the fragment pass, the lighter "
                "one with this GPU's driver (dvcomputerows true asks for the compute pass)");
    else if (!computeRows)
      CLog::Log(LOGINFO, "DVBridge: the rows of 4:2:2 chroma are made by the fragment pass, as "
                         "advancedsettings.xml asks (dvcomputerows)");
    else if (!dvbridge_render_compute_rows_usable(m_renderer))
      CLog::Log(LOGINFO, "DVBridge: the rows of 4:2:2 chroma are made by the fragment pass: the "
                         "compute pass could not be made on this GPU (it takes OpenGL ES 3.1)");
    else
    {
      m_computeRowsSaid = true;
      CLog::Log(LOGINFO, "DVBridge: the rows of 4:2:2 chroma are made by a compute pass that "
                         "fetches each row of 4:2:0 once for 8 of them (the same bytes; dvcomputerows), "
                         "unless it fails on this GPU, which the log then says");
    }
    // Hades: and the conversion of the IPT tunnel (where it is chosen) by one compute pass that
    // takes each pixel once, where the fragment passes take the left pixel of a pair twice; or
    // by neither, where its passes could not be made on this GPU (then the pictures go out as
    // composed, in YCbCr)
    if (!dvbridge_render_can_ipt(m_renderer))
      CLog::Log(LOGWARNING, "DVBridge: the passes of the IPT tunnel could not be made on this GPU: "
                            "where it is chosen, the pictures go out as composed (YCbCr)");
    else if (computeRows && dvbridge_render_compute_ipt_usable(m_renderer))
    {
      m_computeIptSaid = true;
      CLog::Log(LOGINFO, "DVBridge: the conversion of the IPT tunnel, where it is chosen, is made by a "
                         "compute pass that converts each pixel once (dvcomputerows), unless it fails "
                         "on this GPU, which the log then says");
    }
    else if (computeRows)
      CLog::Log(LOGINFO, "DVBridge: the conversion of the IPT tunnel, where it is chosen, is made by "
                         "its fragment passes: the compute pass could not be made on this GPU (it "
                         "takes OpenGL ES 3.1)");
  }
  UseComposerSetting();
  UseGamutSetting();
  UseMmrTableSetting();
  UseCm40DefaultSetting();
  UseSceneRefreshSetting();
  // Hades: the transport that UseSourceTransport() asked for, also for a renderer made after it
  dvbridge_render_use_source_transport(m_renderer, m_sourceWanted);
  dvbridge_render_use_ipt(m_renderer, m_iptWanted);
  // ... and Low-Latency (SetLowLatency())
  if (!dvbridge_render_set_low_latency(m_renderer, m_lowLatencyOn ? &m_lowLatency : nullptr))
    m_lowLatencyOn = false;
  dvbridge_render_set_ll_pattern(m_renderer, m_lowLatencyOn && m_llPattern);
  // ... and HDR over the tunnel (SetTunnel())
  if (!dvbridge_render_set_tunnel(m_renderer, m_tunnelOn))
    m_tunnelOn = false;
  // Hades: and the display management version that UseDisplayManagement() was given
  dvbridge_render_set_display_management(m_renderer, m_displayManagement);
  // ... and whether the display is sent the trims (SendTrims())
  dvbridge_render_send_trims(m_renderer, m_trimsWanted);
  // ... and the form of the metadata (SetMetadataForm())
  dvbridge_render_set_form(m_renderer, m_l5Form, m_formWanted);
  // ... and the black adjustment (SetBlackStep())
  dvbridge_render_set_black_step(m_renderer, m_blackStep);
  // ... and the black lifted in the pixels (SetBlackLift())
  dvbridge_render_set_black_lift(m_renderer, m_blackLift);
  // ... and brighter than mastered in standard output (SetBrighter()), with its shape (SetBrighterShape())
  dvbridge_render_set_brighter(m_renderer, m_brighter);
  dvbridge_render_set_brighter_shape(m_renderer, m_brighterStart, m_brighterHeld);
  pl_opengl_wrap_params output{};
  output.width = 3840;
  output.height = 2160;
  GLint draw, read, red, green, blue, samples, encoding;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glGetIntegerv(GL_RED_BITS, &red);
  glGetIntegerv(GL_GREEN_BITS, &green);
  glGetIntegerv(GL_BLUE_BITS, &blue);
  glGetIntegerv(GL_SAMPLES, &samples);
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK,
      GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
      red == 8 && green == 8 && blue == 8 && samples <= 1 && encoding == GL_LINEAR)
    m_scanout = pl_opengl_wrap(m_gl->gpu, &output);
  // Hades: the default framebuffer, which the packer of the source transport draws into as
  // framebuffer 0 (it is not a texture to unwrap)
  dvbridge_render_set_window(m_renderer, m_scanout);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  m_packer = dvbridge_gl_packer_create(DVBRIDGE_VERTEX, DVBRIDGE_FRAGMENT);
  CLog::Log(LOGDEBUG,
            "DVBridge: GL initialized renderer={} packer={} packed_scanout={} "
            "rgb_bits={}/{}/{} samples={} linear_encoding={} software_allowed={}",
            m_renderer != nullptr, m_packer != nullptr, m_scanout != nullptr,
            red, green, blue, samples, encoding == GL_LINEAR, allowSoftware);
  // Hades: which form of the packing of a composed picture this GPU runs (the same bytes)
  if (m_packer)
    CLog::Log(LOGINFO, "DVBridge: the transport of a composed picture is packed with {}",
              dvbridge_gl_packer_quad(m_packer)
                  ? "one fetch a pixel (the even pixel of a pair taken from its quad)"
                  : "two fetches a pixel (the form with quad operations is not made here)");
  // Hades: ... and whether it can composite the GUI as it packs, for Low-Latency and for the frames
  // of standard Dolby Vision that go out converted (SetDrawnOver()): only in the form with quad
  // operations
  if (m_packer && !dvbridge_gl_packer_gui(m_packer))
    CLog::Log(LOGINFO, "DVBridge: Low-Latency, and frames of standard Dolby Vision that go out "
                       "converted: the GUI is composited over the picture first, as before: the "
                       "packing that composites it as it packs is made only where fragment shaders "
                       "have quad operations, and was not made on this GPU (video/dvguiinplace)");
  // Hades: ... and, for standard Dolby Vision, whether the level 5 block can be measured from the GUI
  // texture (the blend of this GPU rounds as that measure supposes)
  else if (m_packer && m_renderer && !dvbridge_render_can_cover_gui(m_renderer))
    CLog::Log(LOGINFO, "DVBridge: frames of standard Dolby Vision that go out converted: the GUI is "
                       "composited over the picture first, as before: the blend of this GPU does not "
                       "round as the measure of what the GUI draws over the bars from its texture "
                       "supposes (video/dvguiinplace)");
  if (!m_renderer || !m_packer)
    return Fail("renderer-or-packer-initialization");
  return m_renderer && m_packer;
}

void CDVBridgeGLES::Reset()
{
  CLog::Log(LOGDEBUG, "DVBridge: renderer reset render_failures={}", m_failures.Count());
  m_failures.Reset();
  m_reportedFrame = false;
  CDVPlaybackInfo::presented.store(0);
  m_pendingInfo = 0;
  m_pendingDetail = {};
  m_presentedDetail = {};
  m_l1Changes = 0;
  m_prepared = m_packed = false;
  m_direct = false;
  m_reusedSaid = false;
  m_layerTimeSaid = false;
  m_sourceWhyLogged = nullptr;
  m_refusalsCount = 0;
  // (resetting the renderer destroys what libplacebo had cached, and it checks for errors then)
  if (m_gl)
    TakeStaleGLErrors("the renderer is reset");
  dvbridge_renderer_reset(m_renderer);
  // The end of native output: the surfaces of the enhancement layer of this video are let go, and
  // the programs that were linked for it kept for the next sessions.
  LogLayerCache();
  dvbridge_dmabuf_cache_clear(m_layerCache);
  LogShaderPrograms();
  SaveShaderCache();
}

void CDVBridgeGLES::LogShaderPrograms()
{
  // At the end of native output, for the video that was drawn: a program that is compiled while a
  // video plays is linked while a frame waits for it, and this says whether that happened. The
  // ones made while the ways of drawing were made ready before the first frame cost nothing that
  // can be seen.
  const int start = m_programsAtStart;
  const int afterWarm = m_programsAfterWarm;
  m_programsAtStart = m_programsAfterWarm = -1;
  if (!m_shaderCache || start < 0 || afterWarm < start)
    return;
  const int now = pl_cache_objects(m_shaderCache);
  if (now < afterWarm)
    return;
  CLog::Log(LOGINFO,
            "DVBridge: GPU programs compiled for this video: {} ({} while the ways of drawing were "
            "made ready before its first frame, {} after it, each linked while a frame waited for "
            "it)",
            now - start, afterWarm - start, now - afterWarm);
}

bool CDVBridgeGLES::Prepare(const Layer& base, const Layer* enhancement,
                          const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked)
{
  m_prepared = m_packed = false;
  m_direct = false;
  if (!m_renderer || !metadata.Data())
    return Fail("renderer-or-metadata-missing");
  SamplePasses();
  TakeStaleGLErrors("a picture is prepared");
  Cm40Video(base.video, false);
  // Hades: a base layer in BT.1886 (profile 8.2): composed as ETSI GS CCM 001 clause 5.5 says, or
  // not drawn (libplacebo says why); one in HLG (profile 8.4): as one in SMPTE ST 2084 where its RPU
  // declares that, or not drawn
  dvbridge_render_set_base_transfer(m_renderer, base.baseTransfer);
  // Hades: HDR10+ sent as Dolby Vision: this picture's own HDR10+ metadata, which map it in Low-Latency by their
  // tone curve (none for any other picture: as before)
  dvbridge_render_set_hdr10plus(m_renderer, &base.hdr10plus);
  // Hades: and whether its Dolby Vision metadata are Hades' own (their level 1 maximum at most the source display's)
  dvbridge_render_set_own_metadata(m_renderer, base.ownMetadata);
  // Hades (3.0): and whether it is made smaller for the shape of the user's screen, as the user asked
  dvbridge_render_set_smaller(m_renderer, base.fit == KODI::WINDOWING::SCREEN_SHAPE::NativeFit::SMALLER);
  // Hades: a gap of more than 1.5 frames between presented frames refreshes the scene (a frame that
  // was not shown may have started one)
  dvbridge_render_set_frame_period(m_renderer, base.duration);
  // (Hades: the size of the layer given, for the log, also where it is not imported)
  const int layerWidth = enhancement ? enhancement->width : 0;
  const int layerHeight = enhancement ? enhancement->height : 0;
  dvbridge_gl_frame bl{}, el{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes,
                                base.chroma))
    return Fail("base-layer-import");
  double elPts = std::numeric_limits<double>::quiet_NaN();
  if (enhancement)
  {
    if (dvbridge_gl_frame_import(&el, m_gl->gpu, enhancement->layout, enhancement->width,
                                 enhancement->height, enhancement->planes, enhancement->chroma))
    {
      bl.frame.enhancement_layer = &el.frame;
      elPts = enhancement->pts;
      // Hades (3.0.1): the bridge does not add a layer of another time than its picture's, and before this nothing
      // but the count of the pictures without it said so
      if (elPts != base.pts && !m_layerTimeSaid)
      {
        m_layerTimeSaid = true;
        CLog::Log(LOGWARNING,
                  "DVBridge: an enhancement picture came with the time {:.0f} us for a picture of {:.0f} us: it is "
                  "not added to it (said once in a video)",
                  elPts, base.pts);
      }
    }
    else
    {
      // Drawn without the layer (a FEL residual is then omitted and counted) instead of lost.
      Fail("enhancement-layer-import");
      enhancement = nullptr;
    }
  }
  // The fast path produces the exact transport bytes directly. GUI/subtitle
  // frames and non-fullscreen geometry retain the original 32F composition.
  // (Hades: with the source transport, also a picture drawn at its own size elsewhere on the raster.)
  bool packedFailed = false;
  // Hades: why the direct way failed, for the line that gives it up (the composed way that drew the
  // frame after it has said nothing of it)
  const char* packedWhy = nullptr;
  if (allowPacked && m_directUsable && m_scanout && dvbridge_render_direct_fits(m_renderer, geometry))
  {
    m_direct = dvbridge_render_packed(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
                                     base.pts, elPts, geometry, m_scanout, true);
    LogEarlyMask(true);
    if (!m_direct)
    {
      packedFailed = true;
      packedWhy = dvbridge_render_refused(m_renderer) ? dvbridge_render_refused(m_renderer)
                                                      : dvbridge_render_not_drawn(m_renderer);
      // Hades: libplacebo's errors and cache only; the metadata goes on from the last presented
      // frame (a reset here restarted its id and refreshed the scene of the next frame)
      dvbridge_renderer_recover(m_renderer);
    }
  }
  m_prepared = m_direct || dvbridge_render_rgb(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
                                               base.pts, elPts, geometry);
  if (!m_direct)
    LogEarlyMask(false);
  // Hades: a picture drawn again with something over it, taken as its frame before made it (said
  // once in a video)
  if (Reused() && !m_reusedSaid)
  {
    m_reusedSaid = true;
    CLog::Log(LOGINFO,
              "DVBridge: a picture drawn again with something over it (a pause with the OSD, for "
              "example) takes what its frame before made of it: its composition and conversion "
              "are not made again (the same bytes; such frames are not measured as the cost of a "
              "picture; video/dvreuse)");
  }
  LogNotes();
  // Give the packed path up only when it fails on frames that the full-precision path draws: a
  // frame that neither path accepts (its metadata) says nothing about the packed path.
  if (packedFailed && m_prepared && ++m_directFailures >= 3)
  {
    CLog::Log(LOGINFO,
              "DVBridge: packed render unavailable; retaining full-precision composition path (the "
              "last time it failed: {})",
              packedWhy ? packedWhy : "no reason given");
    m_directUsable = false;
  }
  else if (m_direct)
    m_directFailures = 0;
  if (!m_direct)
    m_menuPictures.Used();
  else if (m_menuPictures.Idle())
  {
    KODI::MEMORY::MemoryStatus memory{};
    KODI::MEMORY::GetMemoryStatus(&memory);
    const bool scarce = DVBRIDGE::CMenuPictures::Scarce(memory.availPhys);
    if (const size_t bytes = dvbridge_render_let_go(m_renderer, scarce))
      CLog::Log(LOGINFO, "DVBridge: {} MB let go that only frames with a menu or subtitles use ({} MB of memory left{})",
                bytes >> 20, memory.availPhys >> 20,
                scarce ? ", which is little: the next such frame makes its picture again" : "");
  }
  m_pendingInfo = 0;
  if (m_prepared)
  {
    // The renderer has validated all metadata offsets and extension bounds.
    const auto* parsed = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
    // An enhancement surface can also belong to MEL. Report FEL only when
    // the same mapping used by the renderer actually reconstructs residuals.
    // (Hades: as the render mapped it, which is what mapping the metadata once more as paired
    // with its layer told: a FEL picture whose layer was not paired with it was drawn without
    // its residual, which that counted as omitted.)
    const bool omitted = dvbridge_render_residual_omitted(m_renderer);
    const bool fel = enhancement && dvbridge_render_residual_drawn(m_renderer);
    // a layer that is there and carries no residual: imported or, since it is not drawn, not
    const bool layered = enhancement || m_layerWithoutResidual;
    m_pendingInfo = CDVPlaybackInfo::HDMI | (fel ? CDVPlaybackInfo::FEL : 0u);
    m_pendingDetail = {};
    m_pendingDetail.valid = true;
    m_pendingDetail.enhancement = layered;
    m_pendingDetail.layerNotDecoded = !enhancement && m_layerNotDecoded;
    m_pendingDetail.fel = fel;
    m_pendingDetail.felWithoutLayer = omitted;
    m_pendingDetail.composed = dvbridge_render_composed(m_renderer);
    // Hades: how it goes out; why it goes out converted where the other is asked for, once for each
    // reason (a scaled picture, one that libplacebo does not compose as CCM 001 does...)
    const char* why = nullptr;
    const bool sourceTransport = dvbridge_render_source(m_renderer, &why);
    m_pendingDetail.transport = m_lowLatencyOn     ? 3
                                : sourceTransport ? 0
                                : m_sourceWanted  ? 2
                                                  : 1;
    m_pendingDetail.signalColorSpace = av_dovi_get_color(parsed)->signal_color_space;
    m_pendingDetail.ipt = sourceTransport && dvbridge_render_ipt(m_renderer);
    m_pendingDetail.hdr10PlusCurve = m_lowLatencyOn && dvbridge_render_hdr10plus_curve(m_renderer);
    m_pendingDetail.hdr10PlusFits =
        m_pendingDetail.hdr10PlusCurve && dvbridge_render_hdr10plus_fits(m_renderer);
    if (!sourceTransport && m_sourceWanted && why && why != m_sourceWhyLogged)
    {
      CLog::Log(LOGINFO,
                "DVBridge: frames of this video go out converted to BT.2020, not as composed: "
                "{}",
                why);
      m_sourceWhyLogged = why;
    }
    for (int i = 0; i < parsed->num_ext_blocks; ++i)
    {
      const auto* ext = av_dovi_get_ext(parsed, i);
      const auto level = ext->level;
      if (m_pendingDetail.levelCount < PresentedDetail::MAX_BLOCKS)
        m_pendingDetail.levels[m_pendingDetail.levelCount++] = level;
      if (level == 3 || level == 8 || level == 9 || level == 10 || level == 11 || level == 254)
        m_pendingInfo |= CDVPlaybackInfo::CM4;
      if (level == 1)
      {
        m_pendingDetail.l1[0] = ext->l1.min_pq;
        m_pendingDetail.l1[1] = ext->l1.avg_pq;
        m_pendingDetail.l1[2] = ext->l1.max_pq;
      }
      else if (level == 2)
      {
        if (m_pendingDetail.l2Trims < static_cast<int>(PresentedDetail::MAX_BLOCKS))
          m_pendingDetail.l2Targets[m_pendingDetail.l2Trims] = ext->l2.target_max_pq;
        m_pendingDetail.l2Trims++;
      }
      else if (level == 5)
      {
        m_pendingDetail.l5[0] = ext->l5.left_offset;
        m_pendingDetail.l5[1] = ext->l5.right_offset;
        m_pendingDetail.l5[2] = ext->l5.top_offset;
        m_pendingDetail.l5[3] = ext->l5.bottom_offset;
      }
      else if (level == 6)
      {
        m_pendingDetail.l6[0] = ext->l6.max_cll;
        m_pendingDetail.l6[1] = ext->l6.max_fall;
      }
    }
    // Hades: the light of the scene once the trims of level 3 are in it
    dvbridge_level1 scene{};
    if (dvbridge_level1_effective(metadata.Data(), metadata.Size(), &scene) && scene.applied &&
        std::ranges::any_of(scene.offset, [](int offset) { return offset != 0; }))
    {
      m_pendingDetail.l1Trimmed[0] = scene.min;
      m_pendingDetail.l1Trimmed[1] = scene.avg;
      m_pendingDetail.l1Trimmed[2] = scene.max;
    }
    m_pendingDetail.cm4 = (m_pendingInfo & CDVPlaybackInfo::CM4) != 0;
    // Hades: what every one of its blocks says, for the page of the metadata
    m_pendingDetail.levelDetail.Read(parsed);
    // Hades: the source display of the RPU, and what of its metadata the display is sent, read
    // back from the payload of this frame (the transport carries it; nothing else changes it)
    const AVDOVIColorMetadata* source = av_dovi_get_color(parsed);
    m_pendingDetail.source[0] = source->source_min_pq;
    m_pendingDetail.source[1] = source->source_max_pq;
    unsigned int area[4];
    // (Hades: Low-Latency sends no metadata: nothing of it is shown as sent)
    const int sent = m_lowLatencyOn ? -1
                                    : dvbridge_sent_blocks(dvbridge_render_candidate(m_renderer),
                                                           m_pendingDetail.sent,
                                                           PresentedDetail::MAX_BLOCKS, area);
    if (sent >= 0 && sent <= static_cast<int>(PresentedDetail::MAX_BLOCKS))
    {
      m_pendingDetail.sentCount = sent;
      // (Hades: -1 where no level 5 block is sent: dvbridge_dv_made_area())
      if (area[0] != DVBRIDGE_SENT_NO_L5)
        std::copy(std::begin(area), std::end(area), std::begin(m_pendingDetail.sentL5));
      else
        std::fill(std::begin(m_pendingDetail.sentL5), std::end(m_pendingDetail.sentL5), -1);
    }
    // Hades: the v4.0 part of the content mapping, left out for an older display management
    dvbridge_reading reading{};
    if (dvbridge_candidate_reading(dvbridge_render_candidate(m_renderer), &reading))
    {
      // (Hades: or for any display, as the setting of the content mapping v4.0 asks)
      if (reading.cm40_left_out)
      {
        if (m_cm40Applied == DVBRIDGE_CM40_V29_ONLY && m_displayManagement != 2 &&
            m_displayManagement != 3)
          m_pendingDetail.cm29Set = true;
        else
          m_pendingDetail.cm29For = m_displayManagement;
      }
      // ... and where the v4.0 part cannot be carried in this stream
      m_pendingDetail.cm40Dropped = reading.cm40_dropped != 0;
      // Hades: the scene taken up by brighter than mastered in standard output (SetBrighter())
      if (reading.bright[2] > reading.bright[1])
      {
        m_pendingDetail.brighter[0] = static_cast<int>(reading.bright[1]);
        m_pendingDetail.brighter[1] = static_cast<int>(reading.bright[2]);
      }
      // Hades: the default v4.0 part added (videoscreen.hadesdvcm40), and whether automatically
      m_pendingDetail.cm40Added = reading.cm40_added != 0;
      m_pendingDetail.cm40Auto = reading.cm40_auto;
      m_pendingDetail.cm40AutoNoTrims = reading.cm40_auto && m_cm40Applied == DVBRIDGE_CM40_AUTO_NO_TRIMS;
      // Hades: two level 2 blocks for one target (dvbridge_dv_metadata())
      if (reading.l2_repeated)
        LogWhy(SENT_IN_PART, "two level 2 blocks of the metadata are for one target display, which ETSI TS 103 "
                             "572 does not allow: the first is sent and the other left out, as a licensed "
                             "decoder applies the first");
      if (reading.cm40_auto_revoked && !m_cm40Revoked)
        CLog::Log(LOGINFO,
                  "DVBridge: content mapping v4.0, automatic: a frame of this stream brings {}, so the "
                  "default v4.0 part is no longer added from here to its end (the video goes on as it is)",
                  m_cm40Applied == DVBRIDGE_CM40_AUTO_NO_TRIMS
                      ? "trims of the colourist (level 2) or a v4.0 part of its own"
                      : "a v4.0 part of its own");
      m_cm40Revoked = reading.cm40_auto_revoked;
    }
    if (!m_reportedFrame)
    {
      // Hades: in the log without debugging, to tell a stream whose picture comes out wrong
      // from one that plays right
      CLog::Log(
          LOGINFO,
          "DVBridge: the first picture of this stream: base {}x{} (layout {}{}){}, {}, "
          "content mapping {}; {}; {} bytes of metadata; drawn at {},{} {}x{} by the {} "
          "render, sent {}",
          base.width, base.height, static_cast<int>(base.layout),
          base.baseTransfer == DVBRIDGE_BASE_SDR
              ? "; SDR in BT.1886, composed at 14 bits and converted to SMPTE ST 2084 as ETSI GS "
                "CCM 001 clause 5.5 says"
          : base.baseTransfer == DVBRIDGE_BASE_HLG ? "; HLG, its RPU declaring its HDR picture in "
                                                     "SMPTE ST 2084, composed as ETSI GS CCM "
                                                     "001 composes a base layer in ST 2084"
          : base.baseTransfer == DVBRIDGE_BASE_HLG_TO_PQ
              ? "; HLG sent as Dolby Vision: converted to SMPTE ST 2084 as the BT.2100 reference "
                "display of 1000 cd/m2 shows it, not composed, and not in the source transport"
              : "",
          DescribeLayerSize(base.width, base.height, layerWidth, layerHeight),
          fel       ? "with the residual of its enhancement layer"
          : omitted ? "without the residual of its enhancement layer, which is missing"
          : !enhancement && m_layerNotDecoded
              ? "with an enhancement layer that carries no residual and is not decoded"
          : layered ? "with an enhancement layer that carries no residual"
                    : "no enhancement layer",
          !(m_pendingInfo & CDVPlaybackInfo::CM4)
              ? (m_pendingDetail.cm40Added
                     ? std::string(m_pendingDetail.cm40AutoNoTrims
                                       ? "v2.9, sent with the default v4.0 part added (the "
                                         "automatic choice: no trims in the video)"
                                   : m_pendingDetail.cm40Auto
                                       ? "v2.9, sent with the default v4.0 part added (the "
                                         "automatic choice: mastered brighter than the display)"
                                       : "v2.9, sent with the default v4.0 part added (the "
                                         "setting)")
                     : std::string("v2.9"))
          : m_pendingDetail.cm29Set
              ? std::string("v4.0, sent as v2.9 as the setting asks (videoscreen.hadesdvcm40)")
          : m_pendingDetail.cm29For
              ? StringUtils::Format("v4.0, sent as v2.9 for display management {}",
                                    m_pendingDetail.cm29For)
          : m_pendingDetail.cm40Dropped
              ? std::string("v4.0, sent as v2.9 (its v4.0 part cannot be carried)")
              : std::string("v4.0"),
          DescribeMetadata(metadata.Data()), metadata.Size(), geometry.x, geometry.y,
          geometry.width, geometry.height, m_direct ? "packed" : "float-composition",
          m_pendingDetail.transport == 3
              ? "as Dolby Vision Low-Latency (mapped to the display, YCbCr 4:2:2 at 12 bits, "
                "no metadata)"
          : m_pendingDetail.transport == 0 && m_pendingDetail.ipt
              ? "in IPT-PQ-c2, as licensed players send it (the composer's picture "
                "converted)"
          : m_pendingDetail.transport == 0 ? (m_pendingDetail.signalColorSpace == 2
                                                  ? "as composed (the composer's picture, ICtCp)"
                                                  : "as composed (the composer's picture, YCbCr)")
                                           : "converted to BT.2020");
      // Hades: the blocks of metadata that the display is sent, in their order, and the form of
      // them where it is not Hades' own (SetMetadataForm(): to compare with licensed players)
      if (!m_lowLatencyOn && reading.packets)
      {
        std::string levels;
        for (unsigned int i = 0; i < static_cast<unsigned int>(m_pendingDetail.sentCount) &&
                                 i < static_cast<unsigned int>(PresentedDetail::MAX_BLOCKS);
             ++i)
          levels += (i ? " " : "") + std::to_string(static_cast<unsigned int>(m_pendingDetail.sent[i]));
        std::string form;
        if (reading.l5_left_out)
          form += m_l5Form == DVBRIDGE_L5_NONE
                      ? "; no level 5 block, as licensed set-top boxes send (the setting)"
                  : m_l5Form == DVBRIDGE_L5_UNMADE
                      ? "; no level 5 block: the video has none, and none is made for the bars that the "
                        "player puts around the picture (the setting)"
                      : "; no level 5 block: the video has none to send as it is (the setting)";
        if (reading.l5_as_given)
          form += "; the level 5 block as the video has it, nothing taken out for what is drawn "
                  "over the bars (the setting)";
        form += reading.level_order ? "; the blocks in the order of their level"
                                    : "; the blocks in the order of the video";
        if (reading.l254_zeroed)
          form += "; level 254 sent with version 0, as licensed set-top boxes (the setting)";
        if (reading.l3_added)
          form += "; a neutral level 3 added to content mapping v2.9, as licensed set-top boxes "
                  "(the setting)";
        // Hades: the black adjustment of standard output (videoscreen.hadesdvblackstep), once a video
        if (reading.black_step)
          form += StringUtils::Format(
              "; the black adjusted by {:+d} codes of the trim offset (the setting): {} level 2 and {} "
              "level 8 blocks of the video moved{}{}",
              reading.black_step, reading.black_l2, reading.black_l8,
              reading.black_l2_added
                  ? std::string(", and a neutral level 2 block added for the display's peak, the one "
                                "that the content mapping v4.0 is decided against (the frame sends no "
                                "trims)")
              : reading.black_l2 || reading.black_l8
                  ? std::string()
                  : StringUtils::Format(", and none added: the frame sends no trims and {}",
                                        reading.black_l2_none ? reading.black_l2_none
                                                              : "no level 2 block could be added"),
              reading.black_clamped ? StringUtils::Format(" ({} offsets held at the end of their range)",
                                                          reading.black_clamped)
                                    : std::string());
        // Hades: brighter than mastered in standard output (videoscreen.hadesdvbrighter), once a video: the scene of
        // this frame taken up, or why not
        if (reading.brighter)
          form += reading.bright[2] > reading.bright[1]
                      ? StringUtils::Format(
                            "; brighter than mastered (the setting, {}, not the most faithful): this scene's "
                            "brightest, {:.0f} cd/m2, sent at {:.0f} cd/m2 in the pixels and in the level 1 block, "
                            "from {:.0f} cd/m2 on; {} blocks of trims of the video left out while a scene is taken "
                            "up{}",
                            reading.brighter == DVBRIDGE_BRIGHTER_MIDTONES ? "highlights and mid-tones"
                                                                           : "highlights",
                            dvbridge_trim_pq_to_nits(reading.bright[1] / 4095.0),
                            dvbridge_trim_pq_to_nits(reading.bright[2] / 4095.0),
                            dvbridge_trim_pq_to_nits(reading.bright[0] / 4095.0), reading.bright_left_out,
                            reading.bright_l3 ? ", and its level 3 block sent with no offsets (folded into level 1)"
                                              : "")
                      : StringUtils::Format("; brighter than mastered (the setting): this scene is not taken up, {}",
                                            reading.bright_none ? reading.bright_none : "nothing to take up");
        CLog::Log(LOGINFO, "DVBridge: the display is sent the metadata blocks of levels {}{}",
                  levels.empty() ? std::string("(none)") : levels, form);
        // Hades: the black adjustment on, where it most likely cannot act on this video: why, once a
        // video (DVBlackStep.h, issue #37)
        bool l5Sent = false;
        for (unsigned int i = 0; i < static_cast<unsigned int>(m_pendingDetail.sentCount) &&
                                 i < static_cast<unsigned int>(PresentedDetail::MAX_BLOCKS);
             ++i)
          l5Sent = l5Sent || m_pendingDetail.sent[i] == 5;
        namespace BLACK = KODI::DVBRIDGE::BLACK;
        const unsigned int why = BLACK::WhyNotActing(reading.black_step, m_declaredPeakPq,
                                                     m_pendingDetail.source[1], l5Sent);
        if (why != BLACK::NONE)
          CLog::Log(
              LOGINFO, "DVBridge: the black adjustment ({:+d}) most likely does not act on this video: {}{}{}",
              reading.black_step,
              why & BLACK::MASTER_NOT_ABOVE
                  ? StringUtils::Format(
                        "it is mastered for {:.0f} cd/m2 (the peak of the mastering display of its metadata), "
                        "and the TV declares a peak of {:.0f} cd/m2 for Dolby Vision; a TV that maps the picture "
                        "itself maps, and applies the trims and the adjustment to, only a video mastered brighter "
                        "than its own target, which may be even higher than it declares",
                        dvbridge_trim_pq_to_nits(m_pendingDetail.source[1] / 4095.0),
                        dvbridge_trim_pq_to_nits(m_declaredPeakPq / 4095.0))
                  : std::string(),
              (why & BLACK::MASTER_NOT_ABOVE) && (why & BLACK::NO_L5) ? "; and " : "",
              why & BLACK::NO_L5
                  ? std::string(m_l5Form == DVBRIDGE_L5_NONE
                                    ? "no level 5 block is sent (the setting of the level 5 block leaves it out), "
                                      "and some TVs apply the trim offset only with one (as reported for an LG C1 "
                                      "and a MediaTek TV)"
                                    : "no level 5 block is sent (the metadata of this video have none), and some "
                                      "TVs apply the trim offset only with one (as reported for an LG C1 and a "
                                      "MediaTek TV)")
                  : std::string());
      }
      m_reportedFrame = true;
    }
  }
  dvbridge_gl_frame_release(&el);
  dvbridge_gl_frame_release(&bl);
  if (!m_prepared)
  {
    LogRefusal(dvbridge_render_refused(m_renderer));
    LogWhy(NOT_DRAWN, dvbridge_render_not_drawn(m_renderer));
    return Fail("metadata-validation-or-reconstruction");
  }
  return m_prepared;
}

// (Hades: the transfers of the policy are those of the bridge)
static_assert(DVBRIDGE::BASE_LAYER_PQ == DVBRIDGE_BASE_PQ &&
              DVBRIDGE::BASE_LAYER_SDR == DVBRIDGE_BASE_SDR &&
              DVBRIDGE::BASE_LAYER_HLG == DVBRIDGE_BASE_HLG &&
              DVBRIDGE::BASE_LAYER_HLG_TO_PQ == DVBRIDGE_BASE_HLG_TO_PQ);

const char* CDVBridgeGLES::RefusalCode() const
{
  const int refused = m_renderer ? dvbridge_render_base_refused(m_renderer) : DVBRIDGE_BASE_PQ;
  return refused == DVBRIDGE_BASE_SDR   ? "sdrbase"
         : refused == DVBRIDGE_BASE_HLG ? "hlgbase"
                                        : nullptr;
}

void CDVBridgeGLES::LogRefusal(const char* why)
{
  LogWhy(NOT_SENT, why);
}

void CDVBridgeGLES::LogWhy(const char* what, const char* why)
{
  // Hades: once for each reason in a stream (the bridge's fixed texts: the same reason is the same
  // text), for the first few reasons
  if (!why)
    return;
  const std::pair<const char*, const char*> reason{what, why};
  const auto end = m_refusalsLogged.begin() + m_refusalsCount;
  if (std::find(m_refusalsLogged.begin(), end, reason) != end ||
      m_refusalsCount >= m_refusalsLogged.size())
    return;
  m_refusalsLogged[m_refusalsCount++] = reason;
  CLog::Log(LOGWARNING, "DVBridge: {}: {}", what, why);
}

void CDVBridgeGLES::LogEarlyMask(bool packed)
{
  // Once each, for each kind of render: the bars of a letterboxed picture are written before the
  // reconstruction, which then skips them; or no longer.
  const int early = dvbridge_render_early_mask(m_renderer, packed);
  int& logged = m_earlyMask[packed ? 1 : 0];
  const char* kind = packed ? "packed" : "float-composition";
  if (early == 1 && logged == 0)
    CLog::Log(LOGINFO,
              "DVBridge: {} render writes the area outside the active picture before the "
              "reconstruction",
              kind);
  else if (early == 2 && logged != 2)
    CLog::Log(LOGINFO,
              "DVBridge: {} render no longer writes the area outside the active picture before "
              "the reconstruction (two frames in a row failed with that and not without it)",
              kind);
  logged = std::max(logged, early);
}

void CDVBridgeGLES::LogNotes()
{
  // Hades: how the mapping to the display takes the PQ curves, once it maps (and again if that changes)
  if (const int pq = dvbridge_render_pq_tables(m_renderer); pq != 0 && pq != m_pqTablesSaid)
  {
    m_pqTablesSaid = pq;
    if (pq > 0)
      CLog::Log(LOGINFO, "DVBridge: the PQ curves of the mapping to the display are read from tables "
                         "made in double precision, with no pow() of the GPU (libplacebo-9982)");
    else
      CLog::Log(LOGWARNING, "DVBridge: the PQ curves of the mapping to the display are computed with pow(), "
                            "as before: this GPU cannot make their tables (libplacebo said why above)");
  }
  // Hades: and the gamut mapping table of a picture that was mapped, and how it was made
  LogGamutTable();
  LogGamutMade();
  // Hades: the compute pass of the rows of 4:2:2 chroma that Initialize() said is in use failed (a GL
  // error): the frame was made again by the fragment pass, and so are the rest (dvcomputerows)
  if (m_computeRowsSaid && m_renderer && !dvbridge_render_compute_rows_usable(m_renderer))
  {
    m_computeRowsSaid = false;
    CLog::Log(LOGWARNING, "DVBridge: the compute pass of the rows of 4:2:2 chroma failed on this GPU "
                          "(a GL error): the rows are made by the fragment pass from here on, the "
                          "frame that it failed on included (the same bytes; dvcomputerows)");
  }
  // Hades: and the compute pass of the IPT tunnel (the frame it failed on was converted again by
  // the fragment passes)
  if (m_computeIptSaid && m_renderer && !dvbridge_render_compute_ipt_usable(m_renderer))
  {
    m_computeIptSaid = false;
    CLog::Log(LOGWARNING, "DVBridge: the compute pass of the IPT tunnel failed on this GPU (a GL "
                          "error): its conversion is made by the fragment passes from here on, the "
                          "frame that it failed on included (dvcomputerows)");
  }
  dvbridge_render_notes notes{};
  if (!m_renderer || !dvbridge_render_take_notes(m_renderer, &notes))
    return;
  const dvbridge_reading& r = notes.reading;
  if (notes.l5_master)
    CLog::Log(LOGINFO,
              "DVBridge: the level 5 offsets of this stream ({} {} {} {}) are taken as those of a "
              "3840x2160 master that its picture was cropped or scaled from: blanking margins {} {} {} "
              "{} in the output (as offsets of the picture itself they would be {} {} {} {}{})",
              r.l5[0], r.l5[1], r.l5[2], r.l5[3], r.margins[0], r.margins[1], r.margins[2],
              r.margins[3], r.as_given[0], r.as_given[1], r.as_given[2], r.as_given[3],
              r.as_given[0] + r.as_given[1] + r.as_given[2] + r.as_given[3] == 0
                  ? ", which do not fit it"
                  : "");
  if (notes.l5_ignored)
    CLog::Log(LOGWARNING,
              "DVBridge: the level 5 offsets of this video ({} {} {} {}) cannot describe its "
              "picture: {}. They are left aside for the rest of the video: its frames go out with "
              "the active area of the picture's place (blanking margins {} {} {} {}), and nothing "
              "of the picture is blanked as bars",
              r.l5[0], r.l5[1], r.l5[2], r.l5[3], r.l5_ignored ? r.l5_ignored : "", r.margins[0],
              r.margins[1], r.margins[2], r.margins[3]);
  // Hades: dvbridge_dv_made_area()
  if (notes.l5_none)
    CLog::Log(
        LOGINFO,
        "DVBridge: the RPUs of this stream have no level 5 block (active area) and the picture "
        "fills the 3840x2160 raster: the display is sent no level 5 block either, as the RPU "
        "has none (before, Hades sent one of the whole picture, which some displays take as a "
        "reason to apply the lift of the level 2 trims that they leave aside without it)");
  // Hades: dvbridge_dv_inferred_l1()
  if (notes.l1_none)
    CLog::Log(
        LOGINFO,
        "DVBridge: the RPUs of this stream have no level 1 block (the range of each scene): the "
        "display takes the range of the source display in its place, as ETSI GS CCM 001 6.2.2 has "
        "it{}",
        r.l1_made ? ", and a level 1 block of those values goes before the level 5 block, which "
                    "may not come first"
                  : "");
  // Hades: dvbridge_set_own_metadata() (Low-Latency sends no metadata: there the bridge maps by the scene's own)
  if (notes.l1_capped && !m_lowLatencyOn)
    CLog::Log(
        LOGINFO,
        "DVBridge: the brightest of a scene of this video (level 1 maximum {}, 12-bit PQ, in the "
        "Dolby Vision metadata that Hades makes from its HDR10+ or measures) is above its "
        "mastering display ({}): the display is sent the mastering display's, as the mapping of "
        "some displays fails on a level 1 maximum above the source display",
        r.l1_capped[0], r.l1_capped[1]);
  if (notes.level_skipped)
    CLog::Log(LOGINFO,
              "DVBridge: extension blocks of a level that CCM 001 reserves are left out of the "
              "metadata sent to the display, which ignores them ({} in a frame, the first of level "
              "{})",
              r.skipped, r.skipped_level);
  if (notes.cm40_dropped)
    CLog::Log(LOGWARNING,
              "DVBridge: the content mapping v4.0 part of the metadata of this stream cannot be "
              "carried: {} (a level {} block of {} bytes in the RPU). Its frames go out with the "
              "v2.9 part only (levels 1, 2, 4 and 5, which CCM 001 defines), as to a display of "
              "display management 2 or 3, until the stream ends",
              r.cm40_why ? r.cm40_why : "", r.cm40_level, r.cm40_length);
  if (notes.cm40_added)
    CLog::Log(LOGINFO,
              "DVBridge: the RPUs of this stream have no content mapping v4.0 part: the frames go out "
              "with dovi_tool's default one ({} blocks), as advancedsettings.xml asks (dvcm40default)",
              r.cm40_added);
  if (notes.bl_depth)
    CLog::Log(LOGWARNING,
              "DVBridge: the base layer is decoded to {} bits and its RPU is for {}: such frames are "
              "not reconstructed (they would be, from samples of another scale)",
              notes.bl_bits, notes.rpu_bl_bits);
  if (notes.el_depth)
    CLog::Log(LOGWARNING,
              "DVBridge: the enhancement layer is decoded to {} bits and its RPU is for {}: its "
              "residual is omitted (as when the layer is missing), not added at another scale",
              notes.el_bits, notes.rpu_el_bits);
  if (notes.pairs_missed)
    CLog::Log(LOGINFO,
              "DVBridge: the pixels that the GUI covers in this stream are converted back by the "
              "transport itself, as before: the pass that converts each pair of them once could not "
              "be made or drawn on this GPU (the same bytes, more GPU time)");
  // Hades: level 3 in the mapping to the display (dvbridge_level1_effective())
  if (notes.level3_added)
  {
    const dvbridge_level1& l = notes.level3;
    CLog::Log(LOGINFO,
              "DVBridge: the level 3 offsets of this stream are added to its level 1 where its "
              "pictures are mapped to the display (SMPTE ST 2094-10 6.1.6 to 6.1.9): min {:+} max {:+} "
              "avg {:+} (codes of 2048; PQ {:+.4f} {:+.4f} {:+.4f}), level 1 {} {} {} taken as {:.1f} "
              "{:.1f} {:.1f} (codes of 4095; the first picture that has them)",
              l.offset[0], l.offset[1], l.offset[2], l.offset[0] / 2048.0, l.offset[1] / 2048.0,
              l.offset[2] / 2048.0, l.l1[0], l.l1[1], l.l1[2], static_cast<double>(l.min) * 4095.0,
              static_cast<double>(l.max) * 4095.0, static_cast<double>(l.avg) * 4095.0);
  }
  if (notes.level3_refused)
  {
    const dvbridge_level1& l = notes.level3_not_used;
    CLog::Log(LOGINFO,
              "DVBridge: level 3 offsets of this stream that would take its level 1 out of 0 <= min < "
              "avg < max <= 1 (SMPTE ST 2094-10 6.1.9) are not added: level 1 {} {} {} with min {:+} "
              "max {:+} avg {:+} (codes of 2048); such pictures are mapped to the display by their "
              "level 1 alone (the first picture that has them)",
              l.l1[0], l.l1[1], l.l1[2], l.offset[0], l.offset[1], l.offset[2]);
  }
  // Hades: the clip trim of level 8 in the mapping to the display (dvbridge_level1_clip())
  if (notes.clip_used)
  {
    const dvbridge_level1& l = notes.clip;
    const std::string second =
        l.clip_code[1] ? StringUtils::Format(", and code {} ({:+}) by {:.3f}", l.clip_code[1],
                                             static_cast<int>(l.clip_code[1]) - 2048,
                                             static_cast<double>(l.clip_weight[1]))
                       : std::string();
    CLog::Log(LOGINFO,
              "DVBridge: the clip trim of level 8 of this stream moves the scene's brightest that its "
              "pictures are mapped from to a display of {:.0f} cd/m2: code {} ({:+}) by {:.3f}{}, the "
              "brightest {:.1f} taken as {:.1f} (codes of 4095; the first picture that has it)",
              static_cast<double>(notes.clip_peak), l.clip_code[0],
              static_cast<int>(l.clip_code[0]) - 2048, static_cast<double>(l.clip_weight[0]), second,
              static_cast<double>(l.max) * 4095.0, static_cast<double>(l.max + l.clip) * 4095.0);
  }
  // Hades: the trim pass (level 2, or level 8 where no level 2 block is for the display or the
  // metadata are of content mapping v4.0) of the metadata in the mapping to the display
  // (dvbridge_trims.h)
  if (notes.trim_used || notes.trim_identity || notes.trim_none || notes.trim_off)
  {
    const dvbridge_trim& t = notes.trim;
    std::string targets;
    for (unsigned i = 0; i < t.blocks && i < 8; ++i)
      targets += StringUtils::Format("{}{:.0f}", i ? " " : "",
                                     dvbridge_trim_pq_to_nits(t.targets[i] / 4095.0));
    if (notes.trim_used)
      CLog::Log(LOGINFO,
                "DVBridge: the trim pass (level {}) of the block for {:.0f} cd/m2 (target_max_PQ "
                "{}) is applied to this stream's pictures mapped to the display (its peak {:.0f} "
                "cd/m2): slope {:.4f}, offset {:+.4f}, power {:.4f}, chroma weight {:+.4f}, "
                "saturation gain {:+.4f} (codes {} {} {} {} {}; {}, in PQ as a licensed "
                "decoder applies them; chroma weight and saturation gain to an SDR or a "
                "Low-Latency output only); "
                "the blocks of the stream are for {} cd/m2 (the first picture that has them)",
                t.level, static_cast<double>(t.target_nits), t.target_pq,
                static_cast<double>(notes.trim_peak), static_cast<double>(t.gain),
                static_cast<double>(t.offset), static_cast<double>(t.power),
                static_cast<double>(t.chroma), static_cast<double>(t.saturation), t.code[0],
                t.code[1], t.code[2], t.code[3], t.code[4],
                t.level == 8 ? "level 8: slope, offset and power on twice the range of level 2's, "
                               "over the range from black to the target's peak"
                             : "ETSI TS 103 572 4.3, over the whole range of PQ",
                targets);
    if (notes.trim_identity)
      CLog::Log(LOGINFO,
                "DVBridge: the block of level {} for the display's peak ({:.0f} cd/m2, "
                "target_max_PQ {}) has neutral slope, offset, power, chroma weight and saturation "
                "gain (all five at 2048). The trim pass is skipped for this picture "
                "(first such picture, blocks for {} cd/m2)",
                t.level, static_cast<double>(notes.trim_peak), t.target_pq, targets);
    if (notes.trim_none)
      CLog::Log(LOGINFO,
                "DVBridge: the metadata of this stream have trim blocks (level 2 or 8) for {} cd/m2 "
                "and none taken for the display's peak ({:.0f} cd/m2): its pictures mapped to the "
                "display go out without trims (SMPTE ST 2094-10 and ETSI TS 103 572 define no "
                "way to take a trim pass to another display's peak, and in metadata of content "
                "mapping v4.0 only level 8 is taken, as a licensed decoder does; the first "
                "picture that has them)",
                targets, static_cast<double>(notes.trim_peak));
    if (notes.trim_off)
      CLog::Log(LOGINFO,
                "DVBridge: the metadata of this stream have a level {} block for the display's peak "
                "({:.0f} cd/m2, target_max_PQ {}: slope {:.4f}, offset {:+.4f}, power {:.4f}, "
                "chroma weight {:+.4f}, saturation gain {:+.4f}) that is not applied to its "
                "pictures mapped to the display: {} (its blocks are for {} cd/m2; the first "
                "picture that has it)",
                t.level, static_cast<double>(notes.trim_peak), t.target_pq,
                static_cast<double>(t.gain),
                static_cast<double>(t.offset), static_cast<double>(t.power),
                static_cast<double>(t.chroma), static_cast<double>(t.saturation),
                notes.trim_off_why == DVBRIDGE_TRIMS_OFF_LEFT_OUT
                    ? "the trims are left out (videoscreen.hadesdvnotrims)"
                : notes.trim_off_why == DVBRIDGE_TRIMS_OFF_ASKED
                    ? "the trim pass is turned off (videoscreen.hadesdvtrimpasshdr, on by default)"
                    : "the trim pass is off by default for SDR (videoscreen.hadesdvtrimpass): "
                      "measured against studios' own SDR grades, the trims took the shadows "
                      "further from them (DVBRIDGE_TRIM_PASS_SDR_DEFAULT)",
                targets);
  }
  if (notes.trim_failed)
    CLog::Log(LOGWARNING,
              "DVBridge: the trim pass (level 2 or 8) could not be drawn on this GPU: the "
              "pictures of the rest of this stream mapped to the display go out without it (no "
              "picture was lost)");
  // Hades: the mapping of a video guided by its HDR10+ metadata (dvbridge_hdr10plus_map.h): how
  if (notes.hdr10plus_curve || notes.hdr10plus_statistics)
  {
    const dvbridge_plain_hdr10plus& h = notes.hdr10plus;
    const double brightest = std::max({h.scene_max[0], h.scene_max[1], h.scene_max[2]});
    const double peak = notes.hdr10plus_peak;
    // (Hades: in Dolby Vision Low-Latency, where the player maps the picture, inside Dolby Vision)
    const std::string to =
        notes.hdr10plus_sdr ? StringUtils::Format("SDR (its white {:.0f} cd/m2)", peak)
        : notes.hdr10plus_ll
            ? StringUtils::Format("the display ({:.0f} cd/m2) inside Dolby Vision Low-Latency", peak)
            : StringUtils::Format("the display ({:.0f} cd/m2)", peak);
    if (notes.hdr10plus_curve)
    {
      const double target = h.target;
      const std::string fit =
          std::fabs(target - peak) < 0.5
              ? "the display's peak is that target: the curve as the studio made it"
              : StringUtils::Format(
                    "the display's peak is {} than that target: libplacebo adapts the curve to it "
                    "(SMPTE ST 2094-40 leaves that to the device), towards the identity for a "
                    "brighter display (a scene that fits is not mapped), towards a clip for a "
                    "darker one",
                    peak > target ? "higher" : "lower");
      // (Hades: the first picture's scene held by the display: the curve maps nothing in it,
      // dvbridge_render_hdr10plus_fits())
      const std::string first =
          notes.hdr10plus_fits
              ? StringUtils::Format("; the display holds the first picture's scene ({:.0f} cd/m2 at "
                                    "its brightest): the curve maps nothing in it, and its "
                                    "brightness goes out as mastered",
                                    brightest)
              : std::string();
      CLog::Log(LOGINFO,
                "DVBridge: this video's HDR10+ tone curve maps its pictures to {}: the curve of "
                "SMPTE ST 2094-40 8.7.4 for a display of {:.0f} cd/m2 (knee point {:.4f}, {:.4f}; "
                "{} Bezier curve anchors), on the maxRGB of each pixel over the brightest of its "
                "scene (the highest MaxSCL, {:.0f} cd/m2 in the first picture), by libplacebo's "
                "pl_tone_map_st2094_40; {}{}. Scene by scene, from each picture's own HDR10+ "
                "metadata (the first picture that has them){}",
                to, target, static_cast<double>(h.knee_x), static_cast<double>(h.knee_y),
                h.anchors, brightest, fit, first,
                notes.hdr10plus_ll
                    ? ". In Low-Latency Hades maps the picture and the display shows it as it comes: "
                      "the studio's curve is applied without leaving Dolby Vision; a scene whose "
                      "metadata carry no tone curve is mapped from its level 1, as before"
                    : "");
    }
    if (notes.hdr10plus_statistics)
      CLog::Log(LOGINFO,
                "DVBridge: this video's HDR10+ statistics guide the mapping of its pictures to {}: "
                "the {} curve maps each scene from its brightest (the highest MaxSCL, {:.0f} cd/m2 "
                "in the first picture; its average of maxRGB {:.0f} cd/m2) instead of from the "
                "peak of the mastering display; no tone curve of its own is used (the first "
                "picture that has them)",
                to, dvbridge_hdr10_curve_name(m_convertMapping.curve),
                brightest, static_cast<double>(h.scene_avg));
  }
  if (notes.hdr10plus_ll_failed)
    CLog::Log(LOGINFO,
              "DVBridge: the HDR10+ tone curve could not be drawn on this GPU in Dolby Vision "
              "Low-Latency: the pictures of the rest of this stream are mapped from their level 1, as "
              "without it (no picture was lost)");
}

void CDVBridgeGLES::PQTextureDrawn()
{
  if (m_renderer)
    dvbridge_render_texture_drawn(m_renderer);
}

void CDVBridgeGLES::SetDrawnOver(unsigned int guiTexture,
                                 int width,
                                 int height,
                                 uint64_t composite,
                                 float inPlacePeak,
                                 float inPlaceGamma,
                                 float standardPeak)
{
  dvbridge_render_set_drawn_key(m_renderer, guiTexture ? composite : 0);
  dvbridge_render_set_drawn(m_renderer, guiTexture, width, height);
  // Hades: with Low-Latency the GUI is composited by the packer of the converted transport, only
  // where it has the program for it (made, and no pack with it failed: dvbridge_gl_packer_gui())
  if (m_lowLatencyOn && !dvbridge_gl_packer_gui(m_packer))
    inPlacePeak = 0.0f;
  dvbridge_render_set_gui_in_place(m_renderer, guiTexture ? inPlacePeak : 0.0f, inPlaceGamma);
  // Hades: and so with standard Dolby Vision, in a frame that goes out converted
  // (dvbridge_render_set_gui_in_place_standard())
  if (m_lowLatencyOn || !dvbridge_gl_packer_gui(m_packer))
    standardPeak = 0.0f;
  dvbridge_render_set_gui_in_place_standard(m_renderer, guiTexture ? standardPeak : 0.0f,
                                            inPlaceGamma);
}

bool CDVBridgeGLES::GuiInPlace() const
{
  return m_prepared && !m_direct && dvbridge_render_gui_in_place(m_renderer);
}

bool CDVBridgeGLES::CanCoverInPlace() const
{
  return dvbridge_render_can_cover_placed(m_renderer);
}

bool CDVBridgeGLES::RequestDrawnTiles(unsigned int serial)
{
  return m_prepared && !m_direct && m_renderer && dvbridge_render_tiles_request(m_renderer, serial);
}

int CDVBridgeGLES::PollDrawnTiles(uint8_t* mask, unsigned int& serial)
{
  return m_renderer ? dvbridge_render_tiles_poll(m_renderer, mask, &serial) : -1;
}

bool CDVBridgeGLES::CompletePicture()
{
  // (a frame drawn directly has no picture to draw into; one composed by the converted transport
  // is whole)
  if (!m_prepared || m_direct)
    return true;
  return dvbridge_render_complete(m_renderer);
}

bool CDVBridgeGLES::VerifyBegin()
{
  if (m_verifier)
    return true;
  if (!m_gl || !m_renderer)
    return false;
  TakeStaleGLErrors("the check of the bytes is set up");
  m_verifier = dvbridge_verifier_create(m_gl->gpu, m_log, DVBRIDGE_VERTEX, DVBRIDGE_FRAGMENT);
  return m_verifier != nullptr;
}

void CDVBridgeGLES::VerifyEnd()
{
  if (!m_verifier)
    return;
  dvbridge_verifier_destroy(m_verifier);
  m_verifier = nullptr;
}

bool CDVBridgeGLES::VerifyDraw(const Layer& base,
                               const AVFrame* enhancement,
                               const CDVMetadataBuffer& metadata,
                               dvbridge_geometry geometry,
                               bool direct)
{
  if (!m_verifier || !m_renderer || !metadata.Data())
    return false;
  TakeStaleGLErrors("a frame is checked");
  // (Hades: the HDR10+ metadata of the picture checked, which its reference takes from the renderer: the picture
  // that is drawn next, or the one kept on the screen)
  dvbridge_render_set_hdr10plus(m_renderer, &base.hdr10plus);
  dvbridge_render_set_own_metadata(m_renderer, base.ownMetadata);
  // Hades (3.0): and whether it is made smaller for the shape of the user's screen, as the user asked
  dvbridge_render_set_smaller(m_renderer, base.fit == KODI::WINDOWING::SCREEN_SHAPE::NativeFit::SMALLER);
  dvbridge_gl_frame bl{}, el{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes,
                                base.chroma))
    return false;
  // The enhancement picture anew, with images of its own: not those that the cache keeps of its
  // surface (dvbridge_dmabuf_import_cached()), whatever its metadata says of its residual
  dvbridge_dmabuf imported{};
  bool mapped = false;
  bool layered = false;
  double elPts = std::numeric_limits<double>::quiet_NaN();
  if (enhancement)
  {
    mapped = dvbridge_dmabuf_import(&imported, enhancement);
    layered = mapped && dvbridge_gl_frame_import(&el, m_gl->gpu, imported.layout, enhancement->width,
                                                 enhancement->height, imported.planes,
                                                 enhancement->chroma_location);
    if (layered)
    {
      bl.frame.enhancement_layer = &el.frame;
      elPts = static_cast<double>(enhancement->pts);
    }
  }
  // (a layer that cannot be imported here leaves nothing to check the frame against)
  const bool drawn = (!enhancement || layered) &&
                     dvbridge_verify_draw(m_verifier, m_renderer, &bl.frame, metadata.Data(),
                                          metadata.Size(), base.pts, elPts, geometry, direct,
                                          m_shaderCache);
  if (layered)
    dvbridge_gl_frame_release(&el);
  if (mapped)
    dvbridge_dmabuf_release(&imported);
  dvbridge_gl_frame_release(&bl);
  return drawn;
}

bool CDVBridgeGLES::VerifyResidual() const
{
  return dvbridge_verify_residual(m_verifier);
}

bool CDVBridgeGLES::VerifyKeep()
{
  return m_verifier && dvbridge_verify_keep(m_verifier, 0);
}

bool CDVBridgeGLES::VerifyCompare(unsigned int tag)
{
  return m_verifier && dvbridge_verify_compare(m_verifier, tag);
}

int CDVBridgeGLES::VerifyTake(dvbridge_verify_result& result, unsigned int timeoutMs)
{
  return m_verifier ? dvbridge_verify_take(m_verifier, &result, timeoutMs) : -1;
}

void CDVBridgeGLES::Warm(const Layer& base,
                         const AVFrame* enhancement,
                         const CDVMetadataBuffer& metadata,
                         dvbridge_geometry geometry,
                         unsigned int levels,
                         bool allowPacked,
                         double budgetMs)
{
  if (!m_renderer || !metadata.Data())
    return;
  TakeStaleGLErrors("the ways of drawing are made ready");
  // (Hades: drawn as the frames will be: a base layer in BT.1886 with clause 5.5, one in HLG as the
  // frames are; and, in Low-Latency, a picture of HDR10+ sent as Dolby Vision by its tone curve)
  dvbridge_render_set_base_transfer(m_renderer, base.baseTransfer);
  dvbridge_render_set_hdr10plus(m_renderer, &base.hdr10plus);
  dvbridge_render_set_own_metadata(m_renderer, base.ownMetadata);
  // Hades (3.0): and whether it is made smaller for the shape of the user's screen, as the user asked
  dvbridge_render_set_smaller(m_renderer, base.fit == KODI::WINDOWING::SCREEN_SHAPE::NativeFit::SMALLER);
  dvbridge_gl_frame bl{}, el{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes,
                                base.chroma))
    return;
  // the layer as the frame will import it (with the images kept of its surface)
  if (enhancement && !m_layerCache)
    m_layerCache = dvbridge_dmabuf_cache_create();
  dvbridge_dmabuf imported{};
  bool mapped = false;
  bool layered = false;
  double elPts = std::numeric_limits<double>::quiet_NaN();
  if (enhancement)
  {
    mapped = dvbridge_dmabuf_import_cached(m_layerCache, &imported, enhancement);
    layered = mapped && dvbridge_gl_frame_import(&el, m_gl->gpu, imported.layout, enhancement->width,
                                                 enhancement->height, imported.planes,
                                                 enhancement->chroma_location);
    if (layered)
    {
      bl.frame.enhancement_layer = &el.frame;
      elPts = static_cast<double>(enhancement->pts);
    }
  }
  // (directly where the frames are drawn directly: a picture that fills the raster or, with the
  // source transport, one at its own size anywhere on it, as Prepare() decides it)
  const bool whole = dvbridge_render_direct_fits(m_renderer, geometry);
  const int programs = m_shaderCache ? pl_cache_objects(m_shaderCache) : -1;
  m_programsAtStart = programs;
  dvbridge_warm_report report{};
  dvbridge_render_warm(m_renderer, &bl.frame, metadata.Data(), metadata.Size(), base.pts, elPts,
                       geometry, levels, allowPacked && m_directUsable && whole ? m_scanout : nullptr,
                       m_packer, 0, budgetMs, &report);
  if (layered)
    dvbridge_gl_frame_release(&el);
  if (mapped)
    dvbridge_dmabuf_release(&imported);
  dvbridge_gl_frame_release(&bl);
  TakeStaleGLErrors("the ways of drawing were made ready");
  m_programsAfterWarm = m_shaderCache ? pl_cache_objects(m_shaderCache) : -1;
  const std::string compiled =
      programs >= 0
          ? StringUtils::Format(", {} GPU programs compiled (the others were taken from the cache of "
                                "earlier sessions, or made before)",
                                pl_cache_objects(m_shaderCache) - programs)
          : std::string();
  CLog::Log(LOGINFO,
            "DVBridge: {} of {} ways of drawing the frames of this stream made ready before its "
            "first frame, in {:.0f} ms{}{}{}",
            report.made, report.asked, report.ms, compiled,
            report.left ? StringUtils::Format("; {} left for the frame that first needs them (the "
                                              "{:.0f} ms were up)",
                                              report.left, budgetMs)
                        : std::string(),
            report.failed
                ? StringUtils::Format(
                      "; {} could not be drawn{}", report.failed,
                      report.first_failed
                          ? StringUtils::Format(" (the first: {})", report.first_failed)
                          : std::string())
                : std::string());
  // Hades: what those renders left is cleared, so that the frames do not inherit it; it was
  // cleared without a record (libplacebo logs its own errors when they happen, within the limit
  // on its messages; the OpenGL errors were not logged at all)
  if (report.placebo_errors || report.disabled_hooks || report.gl_errors)
    CLog::Log(LOGWARNING,
              "DVBridge: the ways of drawing made ready left {}{}{}, cleared before the first "
              "frame{}",
              report.placebo_errors
                  ? StringUtils::Format("libplacebo errors 0x{:x} (enum pl_render_error)",
                                        report.placebo_errors)
                  : std::string(),
              report.disabled_hooks ? StringUtils::Format("{}{} hook(s) turned off",
                                                          report.placebo_errors ? ", " : "",
                                                          report.disabled_hooks)
                                    : std::string(),
              report.gl_errors
                  ? StringUtils::Format("{}{} OpenGL error(s), the first 0x{:04x}",
                                        report.placebo_errors || report.disabled_hooks ? ", " : "",
                                        report.gl_errors, report.gl_first)
                  : std::string(),
              (report.placebo_errors & PL_RENDER_ERR_DOVI_COMPOSER)
                  ? "; among them the composer of ETSI GS CCM 001 failed (the frames try it again, "
                    "and compose by libplacebo's reshaping where it fails)"
                  : "");
}

unsigned int CDVBridgeGLES::GetPQTexture() const
{
  const auto texture = m_prepared ? dvbridge_render_texture(m_renderer) : nullptr;
  return texture ? pl_opengl_unwrap(m_gl->gpu, texture, nullptr, nullptr, nullptr) : 0;
}

bool CDVBridgeGLES::Foresee(const CDVMetadataBuffer& metadata,
                            bool enhancement,
                            int l5[4],
                            bool& residual)
{
  std::fill_n(l5, 4, -1);
  residual = false;
  // The mapping that the renderer uses: it checks the metadata, the extension blocks among it,
  // before anything is read, and says whether residuals are reconstructed.
  dvbridge_color color{};
  bool omitted = false;
  if (!metadata.Data() ||
      !dvbridge_map_color(&color, metadata.Data(), metadata.Size(), enhancement, &omitted))
    return false;
  residual = enhancement && color.dovi.nlq_active;
  const auto* parsed = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
  for (int i = 0; i < parsed->num_ext_blocks; ++i)
  {
    const auto* ext = av_dovi_get_ext(parsed, i);
    if (ext->level != 5)
      continue;
    l5[0] = ext->l5.left_offset;
    l5[1] = ext->l5.right_offset;
    l5[2] = ext->l5.top_offset;
    l5[3] = ext->l5.bottom_offset;
  }
  return true;
}

bool CDVBridgeGLES::PrepareHardware(const Layer& base, const AVFrame* enhancement,
                                  const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked,
                                  bool layerWithoutResidual, bool layerNotDecoded)
{
  m_prepared = m_packed = false;
  Cm40Video(base.video, false);
  // Hades: a layer whose RPU says that it carries no residual is left aside, as before; it comes for
  // the log alone (ReportLayers())
  const AVFrame* aside = layerWithoutResidual ? enhancement : nullptr;
  if (layerWithoutResidual)
    enhancement = nullptr;
  m_layerWithoutResidual = !enhancement && layerWithoutResidual;
  m_layerNotDecoded = m_layerWithoutResidual && layerNotDecoded;
  if (!enhancement)
  {
    const bool notDecoded = m_layerNotDecoded;
    const bool result = Prepare(base, nullptr, metadata, geometry, allowPacked);
    if (result)
      ReportLayers(base, nullptr, aside, nullptr, notDecoded, aside != nullptr, metadata);
    m_layerWithoutResidual = m_layerNotDecoded = false;
    return result;
  }
  // (the import of the layer clears them too, without a word)
  TakeStaleGLErrors("a picture is prepared");
  // Hades: the images of a surface of the layer are made once and kept (see dvbridge_dmabuf.h)
  if (!m_layerCache)
    m_layerCache = dvbridge_dmabuf_cache_create();
  dvbridge_dmabuf imported{};
  if (!dvbridge_dmabuf_import_cached(m_layerCache, &imported, enhancement))
  {
    // Drawn without the layer (a FEL residual is then omitted and counted) instead of lost.
    const std::string stage =
        std::string("enhancement-dmabuf-import ") + dvbridge_dmabuf_last_error();
    Fail(stage.c_str());
    // (Hades: for the 10 s lines, where the repeated message is folded)
    m_layerImportFailures.fetch_add(1, std::memory_order_relaxed);
    const bool result = Prepare(base, nullptr, metadata, geometry, allowPacked);
    if (result)
      ReportLayers(base, nullptr, enhancement, nullptr, false, false, metadata);
    return result;
  }
  Layer layer{};
  layer.layout = imported.layout;
  layer.width = enhancement->width;
  layer.height = enhancement->height;
  layer.pts = static_cast<double>(enhancement->pts);
  layer.chroma = enhancement->chroma_location;
  for (int i = 0; i < 3; ++i)
    layer.planes[i] = imported.planes[i];
  bool result = Prepare(base, &layer, metadata, geometry, allowPacked);
  if (result)
    ReportLayers(base, &layer, enhancement, imported.mapping, false, false, metadata);
  dvbridge_dmabuf_release(&imported);
  return result;
}

bool CDVBridgeGLES::DrawEndOfStream(unsigned int framebuffer,
                                    int width,
                                    int height,
                                    bool flipY,
                                    unsigned int& packets,
                                    const char*& why)
{
  packets = 0;
  why = nullptr;
  const dvbridge_candidate* candidate =
      m_renderer ? dvbridge_render_candidate(m_renderer) : nullptr;
  unsigned int count = 0;
  const uint32_t* words = candidate ? dvbridge_packets(candidate, &count) : nullptr;
  uint32_t eos[512] = {};
  unsigned int black[3] = {};
  if (!words || !count)
    why = "the metadata of the last frame are no longer there";
  else if (!dvbridge_eos_packets(words, count, eos, black))
    why = "the packets of the last frame are not those of a frame";
  else if (!m_eos &&
           !(m_eos = m_raster1080 ? dvbridge_gl_eos_create_1080() : dvbridge_gl_eos_create()))
    why = "its GPU program could not be made";
  else if (!dvbridge_gl_eos_draw(m_eos, framebuffer, width, height, eos, count, black, flipY))
    why = "it could not be drawn";
  if (why)
    return false;
  packets = count;
  return true;
}

bool CDVBridgeGLES::DrawStartSignal(unsigned int framebuffer,
                                    int width,
                                    int height,
                                    bool flipY,
                                    unsigned int& packets,
                                    const char*& why)
{
  packets = 0;
  why = nullptr;
  if (!m_renderer)
  {
    why = "the bridge is not set up";
    return false;
  }
  // A black picture: level 1 as dovi_tool clamps a block of black for content mapping v2.9 (min 0,
  // max 2081, average 819, as HDR10 measured as Dolby Vision would send one), the mastering display
  // of dovi_tool's profile 8.1 (1000 to 0.005 cd/m2); the display maps the codes of black to black
  // whatever they say, and they are valid metadata of the tunnel
  AVMasteringDisplayMetadata mastering{};
  mastering.has_luminance = 1;
  mastering.max_luminance = AVRational{1000, 1};
  mastering.min_luminance = AVRational{50, 10000};
  size_t size = 0;
  AVDOVIMetadata* metadata =
      dvbridge_profile81_metadata(0, 2081, 819, nullptr, &mastering, nullptr, true, &size);
  const char* refused = nullptr;
  if (!metadata)
    why = "its metadata could not be made";
  else if (!dvbridge_render_signal(m_renderer, metadata, size, &refused))
    why = refused ? refused : "the serializer refused its metadata";
  av_free(metadata);
  unsigned int count = 0;
  const uint32_t* words =
      why ? nullptr : dvbridge_packets(dvbridge_render_candidate(m_renderer), &count);
  // (the codes of black of the picture that their DM header describes; the copy that
  // dvbridge_eos_packets() marks with EOS is not sent)
  uint32_t marked[512] = {};
  unsigned int black[3] = {};
  if (!why)
  {
    if (!words || !count)
      why = "its metadata gave no packets";
    else if (!dvbridge_eos_packets(words, count, marked, black))
      why = "its packets are not those of a frame";
    else if (!m_eos &&
           !(m_eos = m_raster1080 ? dvbridge_gl_eos_create_1080() : dvbridge_gl_eos_create()))
      why = "its GPU program could not be made";
    else if (!dvbridge_gl_eos_draw(m_eos, framebuffer, width, height, words, count, black, flipY))
      why = "it could not be drawn";
  }
  if (why)
  {
    dvbridge_renderer_recover(m_renderer);
    return false;
  }
  packets = count;
  return true;
}

void CDVBridgeGLES::StartSignalPresented(bool presented)
{
  if (!m_renderer)
    return;
  if (presented && !dvbridge_render_commit(m_renderer))
    CLog::Log(LOGWARNING, "DVBridge: the metadata of the frame that set the Dolby Vision signal up "
                          "could not be committed");
  KeepCm40Decision();
  dvbridge_renderer_reset(m_renderer);
  m_prepared = m_packed = false;
  m_direct = false;
}

bool CDVBridgeGLES::PrepareGraphics(int whitePercent, bool newScene, int expand, int expandStart,
                                    int expandHeld)
{
  m_prepared = m_packed = false;
  m_direct = false;
  m_pendingInfo = 0;
  m_pendingDetail = {};
  if (!m_renderer)
    return Fail("graphics-unavailable");
  SamplePasses();
  Cm40Video(0, true);
  // Hades: with Low-Latency, no metadata: the GUI as it is drawn, which the display shows as it is sent; an SDR
  // video under it expanded to HDR goes up to the peak of the display's Low-Latency target (the mapping's), not to
  // that of UseContentMapping()
  const unsigned int peak =
      m_lowLatencyOn ? dvbridge_graphics_pq_code(m_lowLatency.peak) : m_cm40PeakPq;
  // the metadata of this white (dvbridge_graphics_metadata()), made again only when it changes; the first frame
  // of a white starts a scene. Hades: with an SDR video under the GUI expanded to HDR, those of the expanded
  // picture (dvbridge_graphics_range_expanded()), with the display's peak of UseContentMapping()
  if (!m_graphicsMade || m_graphicsWhite != whitePercent || m_graphicsScene != newScene ||
      m_graphicsExpand != expand || m_graphicsStart != expandStart || m_graphicsHeld != expandHeld ||
      m_graphicsPeak != peak || m_graphicsLowLatency != m_lowLatencyOn)
  {
    av_free(m_graphics);
    m_graphics = nullptr;
    const double white = 203.0 * whitePercent / 100.0;
    dvbridge_graphics_range range{};
    m_graphicsWhy = nullptr;
    const bool ranged =
        expand ? dvbridge_graphics_range_expanded_shaped(white, expand == DVBRIDGE_BRIGHTER_MIDTONES, expandStart,
                                                         expandHeld, peak, &range, &m_graphicsWhy)
               : dvbridge_graphics_range_of(white, &range);
    if (ranged && !m_lowLatencyOn)
      m_graphics = dvbridge_graphics_metadata_of(&range, white, newScene, &m_graphicsSize);
    m_graphicsMade = ranged && (m_lowLatencyOn || m_graphics);
    m_graphicsRange = m_graphicsMade ? range : dvbridge_graphics_range{};
    m_graphicsWhite = m_graphicsMade ? whitePercent : 0;
    m_graphicsScene = newScene;
    m_graphicsExpand = expand;
    m_graphicsStart = expandStart;
    m_graphicsHeld = expandHeld;
    m_graphicsPeak = peak;
    m_graphicsLowLatency = m_lowLatencyOn;
    if (!m_graphicsMade)
      return Fail("graphics-metadata");
  }
  // The frames of the menus follow on from one another (a millisecond apart: the scene goes on, with the same
  // metadata id); their times are their own, and a video's that follow are another stream's.
  m_graphicsPts += 1000.0;
  dvbridge_render_set_frame_period(m_renderer, 0);
  m_prepared = m_lowLatencyOn
                   ? dvbridge_render_graphics(m_renderer, nullptr, 0, m_graphicsPts)
                   : dvbridge_render_graphics(m_renderer, m_graphics, m_graphicsSize, m_graphicsPts);
  if (!m_prepared)
  {
    if (const char* why = dvbridge_render_refused(m_renderer))
      LogRefusal(why);
    return Fail("graphics-prepare");
  }
  return true;
}

bool CDVBridgeGLES::Pack(unsigned int framebuffer, int width, int height, bool flipY, Cover cover)
{
  m_packed = false;
  if (!m_prepared)
    return Fail("pack-without-prepared-frame");
  if (m_direct)
    return m_packed = framebuffer == 0 && width == 3840 && height == 2160 && flipY;
  // Hades: in the transport of the frame (dvbridge_render_pack()); with the GUI composited by the
  // packer of the converted transport as it packs (Low-Latency, or a frame of standard Dolby Vision
  // that goes out converted: SetDrawnOver())
  const bool packerGui = dvbridge_render_gui_in_place(m_renderer) &&
                         (m_lowLatencyOn || !dvbridge_render_source(m_renderer, nullptr));
  m_packed = dvbridge_render_pack(m_renderer, m_packer, framebuffer, width, height, flipY,
                                  cover == Cover::MEASURE ? DVBRIDGE_COVER_MEASURE
                                  : cover == Cover::BARS  ? DVBRIDGE_COVER_BARS
                                  : cover == Cover::BOX   ? DVBRIDGE_COVER_BOX
                                                          : DVBRIDGE_COVER_NONE);
  // Hades: a pack that composites the GUI that failed: this frame is not shown, and the packer
  // never packs so again (SetDrawnOver())
  if (!m_packed && packerGui && !dvbridge_gl_packer_gui(m_packer) &&
      !std::exchange(m_packerGuiFailedSaid, true))
    CLog::Log(LOGWARNING,
              "DVBridge: the packing that composites the GUI as it packs ({}) failed on this GPU: "
              "that frame was not shown, and the GUI is composited over the picture first from the "
              "next frame on",
              m_lowLatencyOn ? "Low-Latency" : "standard Dolby Vision");
  if (!m_packed)
    return Fail("transport-packing");
  // Hades: a bar held in the level 5 area for subtitles that keep coming over it (issue #40): a line
  // when that changes
  if (!m_lowLatencyOn)
  {
    const char* why = nullptr;
    const unsigned int held =
        dvbridge_candidate_subtitle_held(dvbridge_render_candidate(m_renderer), &why);
    if (held != m_subtitleHeldSaid)
    {
      const auto edges = [](unsigned int e)
      {
        static const char* const names[4] = {"left", "right", "top", "bottom"};
        std::string s;
        for (int j = 0; j < 4; ++j)
          if (e >> j & 1)
            s += (s.empty() ? "" : " and ") + std::string(names[j]);
        return s;
      };
      if (const unsigned int taken = held & ~m_subtitleHeldSaid)
        CLog::Log(LOGINFO,
                  "DVBridge: subtitles keep coming over the {} bar: it stays in the active area "
                  "sent to the display (level 5) until none has come over it for 30 s, the "
                  "subtitles are turned off or changed, or the video goes back or starts again, so "
                  "that a display that lifts the shadows inside that area does not lift and lower "
                  "the black of the bar with each line",
                  edges(taken));
      if (const unsigned int let = m_subtitleHeldSaid & ~held)
        CLog::Log(LOGINFO,
                  "DVBridge: the {} bar is no longer held in the active area for subtitles ({}): "
                  "it is black again outside the area sent",
                  edges(let), why ? why : "native output started again");
      m_subtitleHeldSaid = held;
    }
  }
  // Hades: the check of the GUI cache (dvguicachecheck): what the frames that took it copied, and
  // whether every tile copied was the bytes packed again
  unsigned int cached[4];
  if (m_guiCacheCheck && dvbridge_render_gui_cache_tiles(m_renderer, cached) && cached[3])
  {
    ++m_guiCacheFrames;
    for (int i = 0; i < 3; ++i)
      m_guiCacheTiles[i] += cached[i];
    if (cached[2] && !m_guiCacheDiffered)
      CLog::Log(LOGERROR,
                "DVBridge: GUI cache check: {} of {} tiles copied were not the bytes packed again",
                cached[2], cached[0]);
    m_guiCacheDiffered = m_guiCacheDiffered || cached[2];
    if (m_guiCacheFrames >= 240)
    {
      CLog::Log(LOGINFO,
                "DVBridge: GUI cache check: {} frames, {} tiles copied, {} packed into the cache, {} "
                "copied that were not the bytes packed again",
                m_guiCacheFrames, m_guiCacheTiles[0], m_guiCacheTiles[1], m_guiCacheTiles[2]);
      m_guiCacheFrames = 0;
      m_guiCacheTiles[0] = m_guiCacheTiles[1] = m_guiCacheTiles[2] = 0;
    }
  }
  // Hades: what of the metadata the display is sent, read back again: the level 5 block may have
  // been taken out to what was drawn over the bars. (Low-Latency sends no metadata, as Prepare()
  // says: nothing of it is shown as sent, also while something is drawn over the picture, such
  // as the player information itself)
  if (cover != Cover::NONE && m_pendingDetail.valid && !m_lowLatencyOn)
  {
    const auto* candidate = dvbridge_render_candidate(m_renderer);
    unsigned int area[4], margins[4];
    const int sent = dvbridge_sent_blocks(candidate, m_pendingDetail.sent,
                                          PresentedDetail::MAX_BLOCKS, area);
    if (sent >= 0 && sent <= static_cast<int>(PresentedDetail::MAX_BLOCKS))
    {
      const bool areaSent = area[0] != DVBRIDGE_SENT_NO_L5;
      m_pendingDetail.sentCount = sent;
      // (Hades: no level 5 block sent, dvbridge_dv_made_area(): nothing of it taken out either)
      if (areaSent)
        std::copy(std::begin(area), std::end(area), std::begin(m_pendingDetail.sentL5));
      else
        std::fill(std::begin(m_pendingDetail.sentL5), std::end(m_pendingDetail.sentL5), -1);
      m_pendingDetail.sentL5Drawn =
          areaSent && dvbridge_active_area(candidate, margins) &&
          !std::equal(std::begin(area), std::end(area), std::begin(margins));
    }
  }
  return m_packed;
}

void CDVBridgeGLES::SetCoverBox(const int box[4], bool supposed)
{
  dvbridge_render_set_cover_box(m_renderer, box, supposed);
}

void CDVBridgeGLES::SetSubtitles(const int box[4], unsigned int stream)
{
  dvbridge_render_set_subtitles(m_renderer, box, stream);
}

void CDVBridgeGLES::Seeked()
{
  dvbridge_render_seeked(m_renderer);
}

void CDVBridgeGLES::UseSourceTransport(bool use)
{
  m_sourceWanted = use;
  dvbridge_render_use_source_transport(m_renderer, use);
}

void CDVBridgeGLES::UseIpt(bool use)
{
  m_iptWanted = use;
  dvbridge_render_use_ipt(m_renderer, use);
}

bool CDVBridgeGLES::SetRaster(int width, int height)
{
  const bool raster1080 = width == 1920 && height == 1080;
  if (!raster1080 && (width != 3840 || height != 2160))
    return false;
  if (raster1080 == m_raster1080)
    return true;
  if (!m_renderer)
    return false;
  dvbridge_gl_packer* const packer =
      raster1080 ? dvbridge_gl_packer_create_1080(DVBRIDGE_VERTEX, DVBRIDGE_FRAGMENT)
                 : dvbridge_gl_packer_create(DVBRIDGE_VERTEX, DVBRIDGE_FRAGMENT);
  if (!packer || !dvbridge_render_set_raster(m_renderer, width, height))
  {
    dvbridge_gl_packer_destroy(packer);
    return Fail("raster");
  }
  dvbridge_gl_packer_destroy(m_packer);
  m_packer = packer;
  // (made again for this size when a video ends: DrawEndOfStream())
  dvbridge_gl_eos_destroy(m_eos);
  m_eos = nullptr;
  m_raster1080 = raster1080;
  CLog::Log(LOGINFO, "DVBridge: native output goes out at {}x{}{}", width, height,
            raster1080 ? ", with its signal converted to BT.2020 (the composer's own signal goes out "
                         "at 3840x2160 only)"
                       : "");
  return true;
}

bool CDVBridgeGLES::SetTunnel(bool on)
{
  const bool was = m_tunnelOn;
  m_tunnelOn = on;
  bool taken = true;
  if (m_renderer)
    taken = dvbridge_render_set_tunnel(m_renderer, on);
  if (!taken)
    m_tunnelOn = false;
  if (m_tunnelOn != was)
  {
    m_tunnelDrawn = 0;
    m_tunnelAtOnceFailed = 0;
    m_tunnelAtOnceSaid = false;
    CLog::Log(LOGINFO, "DVBridge: native output {}",
              m_tunnelOn ? "carries HDR over the tunnel (YCbCr 4:2:2 at 12 bits in the RGB 8 bpc "
                           "transport, no Dolby Vision)"
                         : "no longer carries HDR over the tunnel");
  }
  return taken;
}

bool CDVBridgeGLES::PrepareTunnel(const Layer& base,
                                  const dvbridge_plain& plain,
                                  dvbridge_view view,
                                  unsigned int tunnelSerial,
                                  bool atOnce)
{
  m_prepared = m_packed = false;
  m_direct = false;
  m_pendingInfo = 0;
  m_pendingDetail = {};
  if (!m_renderer || !m_tunnelOn)
    return Fail("renderer-or-tunnel-missing");
  SamplePasses();
  const CKeptGLState kept;
  TakeStaleGLErrors("a picture of HDR over the tunnel is drawn");
  dvbridge_gl_frame bl{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes,
                                base.chroma))
    return Fail("tunnel-picture-import");
  // Hades (3.0): packed as it is drawn; the first picture both ways, so that the program of this one is
  // compiled before the first frame goes out and not in the middle of the film
  if ((atOnce || !m_tunnelDrawn) && m_tunnelAtOnceFailed < 3 && m_scanout &&
      dvbridge_render_plain_packs(m_renderer, view))
  {
    const bool packed = dvbridge_render_plain_packed(m_renderer, &bl.frame, &plain, view, m_scanout, true);
    m_direct = packed && atOnce;
    if (!packed)
    {
      const char* why = dvbridge_render_not_drawn(m_renderer);
      if (++m_tunnelAtOnceFailed == 3)
        CLog::Log(LOGINFO,
                  "DVBridge: the pictures of HDR over the tunnel are drawn and then packed from here on: three "
                  "could not be packed as they were drawn (the last: {})",
                  why ? why : "no reason given");
      dvbridge_renderer_recover(m_renderer);
    }
    else if (atOnce && !std::exchange(m_tunnelAtOnceSaid, true))
      CLog::Log(LOGINFO, "DVBridge: the pictures of HDR over the tunnel are packed as they are drawn while nothing "
                         "is over them (the same bytes, one pass less)");
  }
  // (the raster of the output: the bridge refuses any other size)
  dvbridge_render_set_picture(m_renderer, tunnelSerial);
  const bool drawn = m_direct || dvbridge_render_plain(m_renderer, &bl.frame, &plain, view, 3840, 2160);
  LogNotes();
  // Hades: the same picture drawn again, taken as its frame before made it (said once)
  if (drawn && dvbridge_render_reused(m_renderer) && !m_reusedSaid)
  {
    m_reusedSaid = true;
    CLog::Log(LOGINFO, "DVBridge: a picture of HDR over the tunnel drawn again (a pause with the OSD, "
                       "for example) takes what its frame before made of it: it is not drawn again (the "
                       "same bytes; the guard of the tunnel does not time such frames; video/dvreuse)");
  }
  dvbridge_gl_frame_release(&bl);
  if (!drawn)
  {
    LogWhy(NOT_DRAWN, dvbridge_render_not_drawn(m_renderer));
    dvbridge_renderer_recover(m_renderer);
    return Fail("tunnel-picture-drawing");
  }
  m_prepared = true;
  if (!m_tunnelDrawn++)
    CLog::Log(
        LOGINFO,
        "DVBridge: an {} picture drawn as it is for the tunnel: {}x{} into {}x{} of the 3840x2160 "
        "raster, its mastering display {} to {} cd/m2, its light {} (largest) and {} (average) "
        "cd/m2 (0: not known); packed as YCbCr 4:2:2 at 12 bits with no metadata in the pixels",
        plain.hlg ? "HLG" : "HDR10", base.width, base.height, view.dst_width, view.dst_height,
        plain.min_luma, plain.max_luma, plain.max_cll, plain.max_fall);
  if (m_failures.Count())
    m_failures.Reset();
  return true;
}

bool CDVBridgeGLES::SetLowLatency(const dvbridge_hdr10_mapping* mapping)
{
  const bool was = m_lowLatencyOn;
  m_lowLatencyOn = mapping != nullptr;
  m_lowLatency = mapping ? *mapping : dvbridge_hdr10_mapping{};
  const auto component = CServiceBroker::GetSettingsComponent();
  m_llPattern = component && component->GetAdvancedSettings() &&
                component->GetAdvancedSettings()->m_videoDVLLPattern;
  bool taken = true;
  if (m_renderer)
  {
    taken = dvbridge_render_set_low_latency(m_renderer, mapping);
    dvbridge_render_set_ll_pattern(m_renderer, taken && mapping && m_llPattern);
  }
  else if (mapping)
  {
    // (taken by the renderer once there is one: Initialize())
    taken = dvbridge_hdr10_mapping_valid(mapping) && mapping->enabled &&
            mapping->target == DVBRIDGE_HDR10_TARGET_HDR10;
  }
  if (!taken)
    m_lowLatencyOn = false;
  if (m_lowLatencyOn != was || (m_lowLatencyOn && m_llPattern))
    CLog::Log(LOGINFO, "DVBridge: native output {}{}",
              m_lowLatencyOn ? "is Dolby Vision Low-Latency" : "is no longer Low-Latency",
              m_lowLatencyOn && m_llPattern
                  ? ", with the test pattern in place of the picture (advancedsettings.xml, "
                    "dvllpattern)"
                  : "");
  return taken;
}

void CDVBridgeGLES::UseDisplayManagement(unsigned int version)
{
  const auto older = [](unsigned int v) { return v == 2 || v == 3; };
  if (older(version) && version != m_displayManagement)
    CLog::Log(LOGINFO,
              "DVBridge: the display reads Dolby Vision display management {}: frames carry the "
              "content mapping v2.9 part of their metadata (levels 1, 2, 4 and 5), and the v4.0 "
              "part (levels 3, 8 to 11 and 254), which a display of that version does not read, "
              "is left out",
              version);
  else if (!older(version) && older(m_displayManagement))
    CLog::Log(LOGINFO, "DVBridge: the display reads Dolby Vision display management {}: frames "
                       "carry all of their metadata",
              version ? std::to_string(version) : std::string("(not known)"));
  m_displayManagement = version;
  dvbridge_render_set_display_management(m_renderer, version);
}

void CDVBridgeGLES::SendTrims(bool send)
{
  m_trimsWanted = send;
  dvbridge_render_send_trims(m_renderer, send);
}

void CDVBridgeGLES::SetMetadataForm(int l5, bool levelOrder, bool l254Zero, bool l3Neutral)
{
  m_l5Form = l5;
  m_formWanted = (levelOrder ? DVBRIDGE_FORM_LEVEL_ORDER : 0u) |
                 (l254Zero ? DVBRIDGE_FORM_L254_ZERO : 0u) |
                 (l3Neutral ? DVBRIDGE_FORM_L3_NEUTRAL : 0u);
  dvbridge_render_set_form(m_renderer, l5, m_formWanted);
}

void CDVBridgeGLES::SetBlackStep(int step)
{
  m_blackStep = step;
  dvbridge_render_set_black_step(m_renderer, step);
}

void CDVBridgeGLES::SetBlackLift(int codes)
{
  m_blackLift = codes;
  dvbridge_render_set_black_lift(m_renderer, codes);
}

void CDVBridgeGLES::SetBrighter(int mode)
{
  m_brighter = mode;
  dvbridge_render_set_brighter(m_renderer, mode);
}

void CDVBridgeGLES::SetBrighterShape(int start, int held)
{
  m_brighterStart = start;
  m_brighterHeld = held;
  dvbridge_render_set_brighter_shape(m_renderer, start, held);
}

unsigned int CDVBridgeGLES::TakeL1Changes()
{
  const unsigned int changes = m_l1Changes;
  m_l1Changes = 0;
  return changes;
}

void CDVBridgeGLES::TimePasses(bool everyFrame)
{
  dvbridge_render_time_passes(m_renderer, true);
  bool placebo = false;
  bool own = false;
  dvbridge_render_passes_timed(m_renderer, &placebo, &own);
  // (a GL without GL_EXT_disjoint_timer_query has no timers: nothing is sampled then)
  m_passTimes = placebo || own;
  if (!m_passTimes)
  {
    dvbridge_render_time_passes(m_renderer, false);
    CLog::Log(LOGINFO, "DVBridge: the GPU time of each pass is not measured: the GL has no "
                       "GL_EXT_disjoint_timer_query");
    return;
  }
  m_passEvery = everyFrame ? 1 : PASS_SAMPLE_EVERY;
  m_passFrame = 0;
  CLog::Log(LOGINFO,
            "DVBridge: the GPU time of each pass is measured in one frame of {}{}: libplacebo's "
            "passes {}, the bridge's own {}",
            m_passEvery, everyFrame ? " (every one, as advancedsettings.xml asks: dvpasstimes)" : "",
            placebo ? "timed" : "not timed", own ? "timed" : "not timed");
}

void CDVBridgeGLES::SamplePasses()
{
  if (!m_passTimes || !m_renderer)
    return;
  dvbridge_render_sample_passes(m_renderer, m_passEvery <= 1 || m_passFrame++ % m_passEvery == 0);
}

std::vector<dvbridge_pass_time> CDVBridgeGLES::TakePassTimes(unsigned int max)
{
  if (!m_passTimes)
    return {};
  std::vector<dvbridge_pass_time> passes(max);
  const unsigned int all = dvbridge_render_take_pass_times(m_renderer, passes.data(), max);
  passes.resize(std::min(all, max));
  return passes;
}

void CDVBridgeGLES::PassTimesLost()
{
  if (m_passTimes)
    dvbridge_render_pass_times_lost(m_renderer);
}

unsigned int CDVBridgeGLES::GetPQFramebuffer()
{
  const auto texture = GetPQTexture();
  if (!texture)
    return 0;
  GLint previous;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previous);
  if (!m_framebuffer)
    glGenFramebuffers(1, &m_framebuffer);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  const bool valid = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previous);
  return valid ? m_framebuffer : 0;
}

// Hades: the composer of the Dolby Vision picture, as UseComposer() asked: ETSI GS CCM 001 unless
// the setting (videoscreen.hadesdvcomposer) or advancedsettings.xml asks for libplacebo's own
// reshaping (<video><dvccmcomposer>false</dvccmcomposer></video>). Logged when it changes the
// renderer's.
void CDVBridgeGLES::UseComposerSetting()
{
  if (!m_renderer || dvbridge_render_ccm_composer(m_renderer) == m_ccmComposer)
    return;
  dvbridge_render_use_ccm_composer(m_renderer, m_ccmComposer);
  CLog::Log(LOGINFO,
            "DVBridge: the picture is composed {}, as the settings ask "
            "(videoscreen.hadesdvcomposer, or dvccmcomposer in advancedsettings.xml)",
            m_ccmComposer ? "as ETSI GS CCM 001 composes it"
                          : "by libplacebo's reshaping, not as ETSI GS CCM 001 composes it");
}

void CDVBridgeGLES::UseComposer(bool ccm)
{
  m_ccmComposer = ccm;
  UseComposerSetting();
}

void CDVBridgeGLES::UseGamutSetting()
{
  if (m_renderer)
    dvbridge_render_set_gamut_table(m_renderer, m_fineGamut ? DVBRIDGE_GAMUT_TABLE_FINE
                                                            : DVBRIDGE_GAMUT_TABLE_STANDARD);
}

// Hades: the composer maps the chroma by MMR with a table for each of its three samples
// (dvbridge_render_use_mmr_table()): the same pictures, bit for bit. As advancedsettings.xml says
// (<video><dvmmrtable>true</dvmmrtable></video>, or false), else where the compiler of this GPU's
// driver makes the table's program the lighter one (DVMmrTableChoice.h: radeonsi, where its
// arithmetic is of integers, and iris); elsewhere every term is computed, as before. With dvpasstimes
// the composer's chroma pass is timed apart ("DV composer: chroma (CCM 001 5.4, MMR table)"); with
// dvverify the frames are checked against the composer that computes every term (the reference of the
// check never takes the table).
void CDVBridgeGLES::UseMmrTableSetting()
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  if (!m_renderer || !settings)
    return;
  const auto& advanced = settings->GetAdvancedSettings();
  namespace TABLE = KODI::DVBRIDGE::MMR_TABLE;
  const TABLE::Why why = TABLE::Choose(advanced->m_videoDVMmrTableAsked, advanced->m_videoDVMmrTable,
                                      GLText(GL_VENDOR), GLText(GL_RENDERER));
  dvbridge_render_use_mmr_table(m_renderer, TABLE::Used(why));
  dvbridge_render_use_mmr_integers(m_renderer, TABLE::IntegersHere(GLText(GL_RENDERER)));
  if (why == TABLE::Why::NOT_MEASURED)
    return;
  if (why == TABLE::Why::ASKED_OFF)
  {
    CLog::Log(LOGINFO, "DVBridge: the composer computes every term of the MMR of the chroma, as "
                       "advancedsettings.xml asks (dvmmrtable)");
    return;
  }
  CLog::Log(LOGINFO,
            "DVBridge: the composer maps the chroma by MMR with a table for each of its samples, {}: "
            "the same pictures{}",
            why == TABLE::Why::ASKED_ON
                ? "as advancedsettings.xml asks (dvmmrtable)"
                : "the lighter program with this GPU's driver (dvmmrtable false turns it off)",
            dvbridge_render_mmr_table(m_renderer)
                ? "; with dvpasstimes its chroma pass is timed apart (\"MMR table\")"
                : ", but this libplacebo has no such table: every term is computed");
}

// Hades: a frame whose RPU has no content mapping v4.0 part is sent with the one that dovi_tool adds as
// its "safe" default (levels 3 with no offsets, 9 DCI-P3 D65, 11 cinema and 254 of CM v4.0.2; no level 8
// trims, no level 10), where advancedsettings.xml asks for it (<video><dvcm40default>true</dvcm40default>
// </video>, dvbridge_render_add_cm40_default()). A test of what a display of display management 4 does
// with it, to be judged on the display; not a conversion of the v2.9 trims. Off by default.
// Hades: and as the setting of the content mapping v4.0 asks (videoscreen.hadesdvcm40,
// UseContentMapping()): as in the video (the default), that default part added, the same decided
// once a stream where the master is brighter than the display, or the v2.9 part only.
void CDVBridgeGLES::UseContentMapping(int mode,
                                      unsigned int displayPeakPq,
                                      unsigned int declaredPeakPq)
{
  m_cm40Mode = mode >= DVBRIDGE_CM40_AS_GIVEN && mode <= DVBRIDGE_CM40_AUTO_NO_TRIMS ? mode : 0;
  m_cm40PeakPq = displayPeakPq;
  m_declaredPeakPq = declaredPeakPq;
  UseCm40DefaultSetting();
}

namespace
{
// Hades: the video of now, for the automatic choice of the content mapping v4.0 (ContentMappingNewVideo())
std::atomic<unsigned int> g_cm40Video{0};
} // namespace

void CDVBridgeGLES::ContentMappingNewVideo()
{
  ++g_cm40Video;
}

unsigned int CDVBridgeGLES::ContentMappingVideo()
{
  return g_cm40Video.load();
}

// (DVBridgeLayers.h names the layouts of dvbridge_gl_layout in this order)
static_assert(DVBRIDGE_NV12 == 0 && DVBRIDGE_P010 == 1 && DVBRIDGE_P012 == 2 &&
              DVBRIDGE_P016 == 3 && DVBRIDGE_YUV420P10 == 4 && DVBRIDGE_YUV444P10 == 5 &&
              DVBRIDGE_YUV420P == 6);

namespace
{
// Hades: the video whose layers the log was last told of (ReportLayers()), for both bridges
std::atomic<unsigned int> g_layersVideo{std::numeric_limits<unsigned int>::max()};

DVBRIDGE_LAYERS::Shape ShapeOf(const CDVBridgeGLES::Layer& layer)
{
  DVBRIDGE_LAYERS::Shape shape;
  shape.width = layer.width;
  shape.height = layer.height;
  shape.layout = static_cast<int>(layer.layout);
  for (int p = 0; p < 2; ++p)
  {
    shape.textureWidth[p] = layer.planes[p].width;
    shape.textureHeight[p] = layer.planes[p].height;
  }
  shape.chroma = layer.chroma;
  return shape;
}

// (a layer that was not imported: its size and chroma, and the layout of its surfaces' format)
DVBRIDGE_LAYERS::Shape ShapeOf(const AVFrame& frame)
{
  DVBRIDGE_LAYERS::Shape shape;
  shape.width = frame.width;
  shape.height = frame.height;
  shape.chroma = frame.chroma_location;
  if (frame.hw_frames_ctx && frame.hw_frames_ctx->data)
  {
    switch (reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data)->sw_format)
    {
      case AV_PIX_FMT_NV12: shape.layout = DVBRIDGE_NV12; break;
      case AV_PIX_FMT_P010: shape.layout = DVBRIDGE_P010; break;
      case AV_PIX_FMT_P012: shape.layout = DVBRIDGE_P012; break;
      case AV_PIX_FMT_P016: shape.layout = DVBRIDGE_P016; break;
      default: break;
    }
  }
  return shape;
}

DVBRIDGE_LAYERS::Surface SurfaceOf(const AVFrame& frame, const AVFrame* mapping)
{
  DVBRIDGE_LAYERS::Surface surface;
  if (frame.hw_frames_ctx && frame.hw_frames_ctx->data)
  {
    const auto* pool = reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data);
    surface.poolWidth = pool->width;
    surface.poolHeight = pool->height;
    surface.poolFormat = av_get_pix_fmt_name(pool->sw_format);
  }
  const auto* descriptor = mapping && mapping->format == AV_PIX_FMT_DRM_PRIME
                               ? reinterpret_cast<const AVDRMFrameDescriptor*>(mapping->data[0])
                               : nullptr;
  if (!descriptor || descriptor->nb_layers < 2 || descriptor->nb_objects < 1 ||
      descriptor->nb_objects > AV_DRM_MAX_PLANES)
    return surface;
  for (int i = 0; i < 2; ++i)
  {
    const AVDRMLayerDescriptor& layer = descriptor->layers[i];
    if (layer.nb_planes < 1)
      return surface;
    const AVDRMPlaneDescriptor& plane = layer.planes[0];
    surface.fourcc[i] = layer.format;
    surface.pitch[i] = static_cast<long long>(plane.pitch);
    surface.modifier[i] = plane.object_index >= 0 && plane.object_index < descriptor->nb_objects
                              ? descriptor->objects[plane.object_index].format_modifier
                              : DVBRIDGE_LAYERS::MOD_INVALID;
  }
  surface.objects = descriptor->nb_objects;
  surface.planes = descriptor->nb_layers;
  return surface;
}
} // namespace

void CDVBridgeGLES::ReportLayers(const Layer& base,
                                 const Layer* layer,
                                 const AVFrame* layerFrame,
                                 const AVFrame* layerMapping,
                                 bool layerNotDecoded,
                                 bool layerSetAside,
                                 const CDVMetadataBuffer& metadata)
{
  // Hades: once a video, in the log without debugging (an idea from CroqueMr's build): what each layer
  // of it is as the bridge has it and what the decoder made of the enhancement layer, with what the RPU
  // of its first picture drawn says of how the picture is composed
  if (!DVBRIDGE_LAYERS::FirstOfVideo(g_layersVideo,
                                      dvbridge_cm40_video_of(base.video, g_cm40Video.load())))
    return;
  DVBRIDGE_LAYERS::Shape enhancement;
  if (layer)
    enhancement = ShapeOf(*layer);
  else if (layerFrame)
    enhancement = ShapeOf(*layerFrame);
  DVBRIDGE_LAYERS::Surface surface;
  if (layerFrame)
    surface = SurfaceOf(*layerFrame, layerMapping);
  const DVBRIDGE_LAYERS::Without without = layerNotDecoded ? DVBRIDGE_LAYERS::Without::NOT_DECODED
                                           : layerSetAside ? DVBRIDGE_LAYERS::Without::SET_ASIDE
                                                            : DVBRIDGE_LAYERS::Without::NONE;
  CLog::Log(LOGINFO, "DVBridge: the layers of this video, as its first picture drawn brings them: {}",
            DVBRIDGE_LAYERS::Describe(ShapeOf(base), layer || layerFrame ? &enhancement : nullptr,
                                      layerFrame ? &surface : nullptr, without, metadata.Data(),
                                      metadata.Size()));
}

void CDVBridgeGLES::Cm40Video(unsigned int picture, bool menus)
{
  if (!m_renderer)
    return;
  // (the video of the picture, not the one of now: the last picture of a video drawn after the next
  // one opened does not decide for it)
  const unsigned int video = dvbridge_cm40_video_of(menus ? 0 : picture, g_cm40Video.load());
  // (the decision kept here, for a renderer made again within this video; dvbridge_set_cm40_video()
  // takes it only where the renderer's own is not of this video)
  dvbridge_render_set_cm40_video(m_renderer, video, menus,
                                 m_cm40Decision.decided && m_cm40Decision.video == video
                                     ? &m_cm40Decision
                                     : nullptr);
  // Hades: and the level 5 offsets left aside for this video, also by a renderer made again within it
  if (!menus && m_l5Why && m_l5Video == video)
    dvbridge_render_ignore_l5(m_renderer, video, m_l5Offsets, m_l5Why);
  // Hades: and the reading of its level 5 offsets as offsets of its picture (ReadL5OfPicture())
  if (!menus && m_l5Picture && m_l5PictureVideo == video)
    dvbridge_render_l5_of_picture(m_renderer, video, true);
}

namespace
{
// Hades: the last decision of IgnoreL5(), for L5LeftAside() (the player thread reads it)
std::mutex g_l5AsideLock;
bool g_l5Aside = false;
unsigned int g_l5AsideVideo = 0;
unsigned int g_l5AsideOffsets[4] = {};
// Hades: the last decision of ReadL5OfPicture(), for L5OfPicture() (under g_l5AsideLock)
bool g_l5Picture = false;
unsigned int g_l5PictureVideo = 0;
} // namespace

void CDVBridgeGLES::ReadL5OfPicture(unsigned int picture, bool on)
{
  const unsigned int video = dvbridge_cm40_video_of(picture, g_cm40Video.load());
  if (on)
  {
    m_l5Picture = true;
    m_l5PictureVideo = video;
  }
  else if (m_l5Picture && m_l5PictureVideo == video)
    m_l5Picture = false;
  dvbridge_render_l5_of_picture(m_renderer, video, on);
  std::lock_guard lock(g_l5AsideLock);
  if (on)
  {
    g_l5Picture = true;
    g_l5PictureVideo = picture;
  }
  else if (g_l5Picture && g_l5PictureVideo == picture)
    g_l5Picture = false;
}

bool CDVBridgeGLES::L5OfPicture(unsigned int video)
{
  std::lock_guard lock(g_l5AsideLock);
  return g_l5Picture && g_l5PictureVideo == video;
}

void CDVBridgeGLES::IgnoreL5(unsigned int picture, const unsigned int offsets[4], const char* why)
{
  m_l5Video = dvbridge_cm40_video_of(picture, g_cm40Video.load());
  std::copy(offsets, offsets + 4, m_l5Offsets);
  m_l5Why = why;
  dvbridge_render_ignore_l5(m_renderer, m_l5Video, m_l5Offsets, why);
  // (Hades: for the zoom to the active area: left aside, or taken again where they are the ones)
  std::lock_guard lock(g_l5AsideLock);
  if (why)
  {
    g_l5Aside = true;
    g_l5AsideVideo = picture;
    std::copy(offsets, offsets + 4, g_l5AsideOffsets);
  }
  else if (g_l5Aside && g_l5AsideVideo == picture &&
           std::equal(offsets, offsets + 4, g_l5AsideOffsets))
    g_l5Aside = false;
}

bool CDVBridgeGLES::L5LeftAside(unsigned int video, const unsigned int offsets[4])
{
  std::lock_guard lock(g_l5AsideLock);
  return g_l5Aside && g_l5AsideVideo == video && std::equal(offsets, offsets + 4, g_l5AsideOffsets);
}

void CDVBridgeGLES::KeepCm40Decision()
{
  dvbridge_cm40_decision decision{};
  if (m_renderer && dvbridge_render_cm40_decision(m_renderer, &decision))
    m_cm40Decision = decision;
}

// Hades: every frame of native output sent as the first picture of a scene (scene_refresh_flag 1, whatever
// the RPU says), where advancedsettings.xml asks for it (<video><dvscenerefreshall>true</dvscenerefreshall>
// </video>, dvbridge_render_refresh_all()). A comparison on a display: its mapping then follows each frame on
// its own, without the filtering over time that it applies between the frames of a scene. Off by default: the
// flag of the RPU, as a licensed player sends it. Said in the log when it changes.
void CDVBridgeGLES::UseSceneRefreshSetting()
{
  if (!m_renderer)
    return;
  const auto settings = CServiceBroker::GetSettingsComponent();
  const bool all = settings && settings->GetAdvancedSettings() &&
                   settings->GetAdvancedSettings()->m_videoDVSceneRefreshAll;
  dvbridge_render_refresh_all(m_renderer, all);
  if (static_cast<int>(all) == m_refreshAllApplied)
    return;
  const bool said = m_refreshAllApplied >= 0;
  m_refreshAllApplied = all;
  if (all)
    CLog::Log(LOGINFO,
              "DVBridge: every frame is sent as the first picture of a scene (scene_refresh_flag "
              "1, whatever its RPU says), as advancedsettings.xml asks (dvscenerefreshall): a "
              "comparison; the display's mapping follows each frame on its own");
  else if (said)
    CLog::Log(LOGINFO, "DVBridge: frames are sent with the scene_refresh_flag of their RPU again");
}

void CDVBridgeGLES::UseCm40DefaultSetting()
{
  if (!m_renderer)
    return;
  const auto settings = CServiceBroker::GetSettingsComponent();
  const bool expert = settings && settings->GetAdvancedSettings()->m_videoDVCm40Default;
  const int mode = expert ? DVBRIDGE_CM40_ADD : m_cm40Mode;
  dvbridge_render_set_cm40(m_renderer, mode, m_cm40PeakPq);
  if (mode == m_cm40Applied)
    return;
  m_cm40Applied = mode;
  if (mode == DVBRIDGE_CM40_ADD)
    CLog::Log(LOGINFO,
              "DVBridge: RPUs without a content mapping v4.0 part are sent with dovi_tool's default "
              "one (levels 3 with no offsets, 9 DCI-P3 D65, 11 cinema and 254 of CM v4.0.2; no level "
              "8 trims), as {} asks: for a display of display management 4, not a conversion of the "
              "v2.9 trims",
              expert ? "advancedsettings.xml (dvcm40default)" : "the setting (videoscreen.hadesdvcm40)");
  else if (mode == DVBRIDGE_CM40_AUTO)
    CLog::Log(LOGINFO,
              "DVBridge: content mapping v4.0, automatic (videoscreen.hadesdvcm40): dovi_tool's default "
              "v4.0 part is added to a stream whose first RPU has none and whose mastering display is "
              "brighter than the display ({}), decided once a stream",
              m_cm40PeakPq ? StringUtils::Format("its peak {:.0f} cd/m2 from its Dolby Vision block",
                                                 PQToNitsLevel(m_cm40PeakPq))
                           : std::string("whose peak is not known: never added"));
  else if (mode == DVBRIDGE_CM40_AUTO_NO_TRIMS)
    CLog::Log(LOGINFO,
              "DVBridge: content mapping v4.0, automatic 2 (videoscreen.hadesdvcm40): dovi_tool's default "
              "v4.0 part is added to a stream whose first RPU has neither a v4.0 part nor trims of the "
              "colourist (level 2), decided once a stream, and no longer from a frame that brings either");
  else if (mode == DVBRIDGE_CM40_V29_ONLY)
    CLog::Log(LOGINFO,
              "DVBridge: frames carry the content mapping v2.9 part of their metadata only, as the "
              "setting asks (videoscreen.hadesdvcm40): the v4.0 part is left out for any display");
}

// (a 12-bit PQ level in cd/m2, SMPTE ST 2084)
double CDVBridgeGLES::PQToNitsLevel(unsigned int level)
{
  const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096,
               c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
  const double e = std::pow(std::min(level, 4095u) / 4095.0, 1 / m2);
  return 10000 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1 / m1);
}

void CDVBridgeGLES::UseGamutTable(bool fine)
{
  m_fineGamut = fine;
  UseGamutSetting();
}

void CDVBridgeGLES::LogGamutTable()
{
  dvbridge_gamut_table table{};
  if (!m_renderer || !dvbridge_render_gamut_table(m_renderer, &table))
    return;
  if (m_gamutLogged && table.asked == m_gamutLast.asked && table.used == m_gamutLast.used &&
      table.fine_failed == m_gamutLast.fine_failed && table.format == m_gamutLast.format)
    return;
  m_gamutLogged = true;
  m_gamutLast = table;
  if (!table.format)
  {
    // (libplacebo-9950: none of 16-bit unorm, 32-bit or 16-bit floats with linear filtering)
    CLog::Log(LOGWARNING, "DVBridge: the graphics card filters no texture format that the gamut "
                          "mapping table can be kept in: libplacebo maps the colours that the "
                          "display cannot show by saturation, not perceptually");
    return;
  }
  const bool fine = table.used == DVBRIDGE_GAMUT_TABLE_FINE;
  CLog::Log(table.fine_failed ? LOGWARNING : LOGINFO,
            "DVBridge: the gamut mapping table is the {} one, {}x{}x{} in {}, {:.0f} MiB of the "
            "graphics card's memory{}",
            fine ? "finer" : "standard", table.size[0], table.size[1], table.size[2], table.format,
            static_cast<double>(table.bytes) / 1048576.0,
            table.fine_failed ? ": the finer one that the settings ask for "
                                "(videoscreen.hadesdvgamutfine) could not be made"
            : fine            ? ", as the settings ask (videoscreen.hadesdvgamutfine)"
                              : "");
}

void CDVBridgeGLES::UseGamutAheadSetting()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  m_gamutAhead = !advanced || advanced->m_videoDVGamutAhead;
  dvbridge_render_use_gamut_ahead(m_renderer, m_gamutAhead);
}

void CDVBridgeGLES::LogGamutMade()
{
  // Hades: the gamut mapping table that the first picture of a mapping needs, made ahead on a
  // thread of its own from when the mapping was set (dvbridge_render_gamut_made()). It was made by
  // that picture, on the thread that draws, while the picture and the interface waited for it: a
  // long pass of the interface at the start of a video (issue #3). Once for each table taken
  // (a renderer keeps its table for the videos of the same mapping).
  dvbridge_gamut_made made{};
  if (!m_renderer || !dvbridge_render_gamut_made(m_renderer, &made) ||
      made.serial == m_gamutMadeLogged)
    return;
  m_gamutMadeLogged = made.serial;
  if (made.ahead)
    CLog::Log(LOGINFO,
              "DVBridge: the gamut mapping table was made ahead, on a thread of its own, in {:.0f} "
              "ms; the first picture that maps needed it {:.0f} ms after it was asked for, {}",
              made.make_ms, made.lead_ms,
              made.wait_ms >= 0.5
                  ? StringUtils::Format("and waited {:.0f} ms for the rest of it", made.wait_ms)
                  : std::string("and did not wait for it"));
  else
    CLog::Log(LOGINFO,
              "DVBridge: the gamut mapping table was made while a picture waited for it, in {:.0f} "
              "ms, on the thread that draws{}",
              made.make_ms,
              made.ahead_other ? " (the one made ahead was for another mapping)"
              : !m_gamutAhead  ? " (advancedsettings.xml: dvgamutahead is off)"
                               : "");
}

bool CDVBridgeGLES::InitializeConversion(bool allowSoftware)
{
  if (m_gl)
    return m_conversion && m_renderer && m_copier;
  pl_opengl_params params{};
  params.get_proc_addr = reinterpret_cast<pl_voidfunc_t (*)(const char*)>(eglGetProcAddress);
  params.egl_display = eglGetCurrentDisplay();
  params.egl_context = eglGetCurrentContext();
  params.allow_software = allowSoftware;
  // Hades: the GPU time of each pass, as for native output (Initialize()): of the pictures converted,
  // adapted to the display or upscaled
  const auto component = CServiceBroker::GetSettingsComponent();
  const bool everyFrame = component && component->GetAdvancedSettings()->m_videoDVPassTimes;
  params.gles_timer_queries = true;
  if (params.egl_context == EGL_NO_CONTEXT)
    return Fail("egl-context");
  // Kodi goes on drawing its frame after this, and libplacebo changes the GL state when it
  // looks at what the context can do.
  const CKeptGLState kept;
  if (!m_log)
  {
    pl_log_params logging{};
    logging.log_cb = LogPlacebo;
    logging.log_priv = &m_logMessages;
    logging.log_level = PL_LOG_WARN;
    m_log = pl_log_create(PL_API_VER, &logging);
  }
  TakeStaleGLErrors("libplacebo is set up");
  m_gl = pl_opengl_create(m_log, &params);
  if (!m_gl)
    return Fail("libplacebo-opengl");
  UseShaderCache();
  m_conversion = true;
  m_renderer = dvbridge_renderer_create_hdr10(m_gl->gpu, m_log);
  if (m_renderer)
    TimePasses(everyFrame);
  // Hades: the last steps of the colour, where any is set (SetLuts())
  if (m_renderer)
  {
    dvbridge_render_set_luts(m_renderer, &m_luts);
    dvbridge_render_set_lut_half(m_renderer, m_lutHalf);
  }
  if (m_renderer)
    dvbridge_render_set_chroma_edges(m_renderer, m_chromaEdges);
  UseGamutAheadSetting();
  UseComposerSetting();
  UseGamutSetting();
  UseMmrTableSetting();
  m_copier = dvbridge_gl_copier_create();
  CLog::Log(LOGDEBUG, "DVBridge: GL initialized for output as HDR10 renderer={} copier={}",
            m_renderer != nullptr, m_copier != nullptr);
  if (!m_renderer || !m_copier)
    return Fail("renderer-or-copier-initialization");
  return true;
}

void CDVBridgeGLES::RequestConversion(unsigned int video, ConversionPath path)
{
  // The bridge can survive a change of movies. A late picture keeps its own video.
  const unsigned int number = video ? video : ContentMappingVideo();
  if (number != m_convertVideo)
  {
    m_convertVideo = number;
    m_convertSerial = 0;
    m_convertCopied = false;
    m_convertWay.Restart();
  }
  m_convertRequest = path;
}

// Hades: a framebuffer that pictures are drawn into at once, as libplacebo draws into it: the window's own, or one of
// the buffers that go out in turn (COwnScanout), each wrapped once
pl_tex CDVBridgeGLES::WrapOutput(unsigned int framebuffer, int width, int height)
{
  for (const Output& output : m_outputs)
    if (output.framebuffer == framebuffer && output.width == width && output.height == height &&
        output.levels == m_convertWindowLevels)
      return output.texture;
  // (the buffers of an output that is gone: no window has more than these)
  if (m_outputs.size() >= 6)
    ForgetOutputs();
  std::erase_if(m_outputs,
                [&](Output& output)
                {
                  if (output.framebuffer != framebuffer)
                    return false;
                  pl_tex_destroy(m_gl->gpu, &output.texture);
                  return true;
                });
  pl_opengl_wrap_params wrap{};
  wrap.framebuffer = framebuffer;
  wrap.width = width;
  wrap.height = height;
  const pl_tex texture = pl_opengl_wrap(m_gl->gpu, &wrap);
  if (texture)
    m_outputs.push_back({framebuffer, width, height, m_convertWindowLevels, texture});
  return texture;
}

void CDVBridgeGLES::ForgetOutputs()
{
  for (Output& output : m_outputs)
    pl_tex_destroy(m_gl->gpu, &output.texture);
  m_outputs.clear();
}

// Hades: a picture drawn, at once into the window where that is how the next one goes (CConversionWay), or into its
// texture. One that OpenGL or libplacebo could not draw at once is drawn into the texture in the same frame, over what
// it left; one refused by its metadata has drawn nothing.
bool CDVBridgeGLES::DrawConversion(bool again,
                                   unsigned int serial,
                                   int width,
                                   int height,
                                   const std::function<bool()>& draw)
{
  const bool formed = m_convertCodes == 2;
  const bool direct =
      formed && !again &&
      m_convertWay.New(true, DVBRIDGE::RefusedAhead(m_convertRefused.load(std::memory_order_relaxed), serial));
  m_convertAtOnce = false;
  if (direct)
  {
    if (const pl_tex output = WrapOutput(m_convertFramebuffer, width, height))
    {
      dvbridge_render_set_direct(m_renderer, output);
      if (draw())
      {
        m_convertAtOnce = true;
        if (!m_convertedAtOnce++)
          CLog::Log(LOGINFO, "DVBridge: pictures shown for one refresh are drawn at once into the window; one shown "
                             "again is drawn into a texture (the same bytes)");
        if (m_convertWay.Release())
          if (const size_t bytes = dvbridge_render_hdr10_release(m_renderer))
            CLog::Log(LOGDEBUG, "DVBridge: the textures of the pictures let go ({} MB)", bytes >> 20);
        m_convertWay.Made();
        return true;
      }
      if (dvbridge_render_refused(m_renderer))
        return false;
      LogWhy(NOT_DRAWN, dvbridge_render_not_drawn(m_renderer));
      dvbridge_renderer_recover(m_renderer);
    }
    m_convertWay.Failed();
  }
  const bool drawn = draw();
  if (formed && drawn && !direct)
    m_convertWay.Made();
  else if (formed && !drawn && !dvbridge_render_refused(m_renderer))
    m_convertWay.Failed();
  return drawn;
}

bool CDVBridgeGLES::PrepareConversion(const Layer& base,
                                      const AVFrame* enhancement,
                                      const CDVMetadataBuffer& metadata,
                                      dvbridge_view view,
                                      int width,
                                      int height,
                                      unsigned int serial,
                                      bool layerNotDecoded,
                                      uintptr_t epoch)
{
  // The same picture for the same place again: the texture holds it. One that could not be
  // reconstructed is tried again (what failed may have passed), and counts once.
  RequestConversion(base.video, ConversionPath::REBUILT);
  const bool again = serial != 0 && serial == m_convertSerial && width == m_convertAskedWidth &&
                     height == m_convertAskedHeight && SameView(view, m_convertAsked) &&
                     base.view == m_convertAskedEye;
  m_convertDrawnNow = false;
  // (Hades: one that was drawn at once into the window is drawn again, into the texture that shows it from then on)
  const bool repeat = again && m_convertDrawn && m_convertPath == m_convertRequest;
  if (repeat)
    m_convertWay.Repeated();
  if (repeat && !m_convertAtOnce)
    return true;
  // The base layer is still available. Without metadata there is no
  // reconstruction to retry or time on every refresh of a paused picture.
  if (again && m_convertDrawn && !metadata.Data())
    return false;
  SamplePasses();
  m_convertSerial = serial;
  m_convertAsked = view;
  m_convertAskedEye = base.view;
  m_convertAskedWidth = width;
  m_convertAskedHeight = height;
  // A failed import leaves the other path's picture intact for this serial.
  m_convertDrawn = again && m_convertDrawn;
  if (!m_conversion || !m_renderer || !metadata.Data())
  {
    m_convertFailed += again ? 0 : 1;
    return Fail("renderer-or-metadata-missing");
  }
  if (m_convertSdrRefused)
  {
    m_convertFailed += again ? 0 : 1;
    return Fail("sdr-mapping-not-valid");
  }
  // Kodi goes on drawing its frame after this (the GUI over the video).
  const CKeptGLState kept;
  TakeStaleGLErrors("a picture is reconstructed");
  // Hades: a base layer in BT.1886 (profile 8.2): reconstructed as ETSI GS CCM 001 clause 5.5 says,
  // or not at all (after 48 such pictures the video goes the way Kodi plays it, from its base layer);
  // one in HLG (profile 8.4) as one in SMPTE ST 2084 where its RPU declares that (one whose RPU does
  // not never comes here: VideoPicture::doviBaseRefused)
  dvbridge_render_set_base_transfer(m_renderer, base.baseTransfer);
  // (Hades: the size of the layer given, for the log, also where it is not imported)
  const int layerWidth = enhancement ? enhancement->width : 0;
  const int layerHeight = enhancement ? enhancement->height : 0;
  dvbridge_gl_frame bl{}, el{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes,
                                base.chroma))
  {
    m_convertFailed += again ? 0 : 1;
    return Fail("base-layer-import");
  }
  // The enhancement layer as for native output: a picture that cannot be had is left out (the
  // residual of a FEL picture is then omitted), not a reason to lose the frame.
  // Hades: and one whose residual the metadata does not reconstruct (MEL, or NLQ that changes
  // nothing) is not imported: libplacebo leaves such a layer out before it draws anything.
  dvbridge_color residual{};
  const bool unused = enhancement && dvbridge_map_color(&residual, metadata.Data(), metadata.Size(),
                                                        true, nullptr) &&
                      !residual.dovi.nlq_active;
  // (Hades: for the log, the layer as it was given, also one set aside: ReportLayers())
  const AVFrame* given = enhancement;
  if (unused)
    enhancement = nullptr;
  dvbridge_dmabuf imported{};
  bool mapped = false;
  bool layered = false;
  double elPts = std::numeric_limits<double>::quiet_NaN();
  if (enhancement)
  {
    if (!m_layerCache)
      m_layerCache = dvbridge_dmabuf_cache_create();
    mapped = dvbridge_dmabuf_import_cached(m_layerCache, &imported, enhancement);
    if (mapped)
      layered = dvbridge_gl_frame_import(&el, m_gl->gpu, imported.layout, enhancement->width,
                                         enhancement->height, imported.planes,
                                         enhancement->chroma_location);
    if (layered)
    {
      bl.frame.enhancement_layer = &el.frame;
      elPts = static_cast<double>(enhancement->pts);
    }
    else if (mapped)
      Fail("enhancement-layer-import");
    else
      Fail((std::string("enhancement-dmabuf-import ") + dvbridge_dmabuf_last_error()).c_str());
  }
  // Hades: named by its serial: a picture that the renderer drew from the same inputs into the other of its two
  // textures is taken from there (the other eye's view of a 3D picture is drawn between the refreshes that show this
  // one again, so the test above does not find it)
  dvbridge_render_set_picture(m_renderer, serial);
  const bool drawn = DrawConversion(again, serial, width, height,
                                    [&]
                                    {
                                      return dvbridge_render_hdr10(m_renderer, &bl.frame, metadata.Data(),
                                                                   metadata.Size(), base.pts, elPts, view, width,
                                                                   height);
                                    });
  LogNotes();
  if (repeat && drawn)
    ++m_convertedForRepeat;
  else if (drawn)
  {
    // FEL only when the mapping that the renderer used reconstructs residuals, as for native
    // output
    const bool omitted = dvbridge_render_residual_omitted(m_renderer);
    const bool fel = layered && dvbridge_render_residual_drawn(m_renderer);
    m_convertEpoch = epoch;
    m_convertComposed = dvbridge_render_composed(m_renderer);
    m_convertedReshaped += m_convertComposed == DVBRIDGE_COMPOSED_RESHAPING ? 1 : 0;
    m_convertView = view;
    m_convertWidth = width;
    m_convertHeight = height;
    m_convertedFel += fel ? 1 : 0;
    // (Hades: a MEL layer that was not decoded, VideoPicture::doviLayerNotDecoded: "MELSKIP")
    m_convertLayers = fel                          ? "FEL"
                      : omitted                    ? "FELGAP"
                      : !layered && layerNotDecoded ? "MELSKIP"
                      : layered || unused          ? "MEL"
                                                   : "BL";
    // Hades: and what the blocks of its RPU say, for the page of the metadata
    m_convertLevels.Read(reinterpret_cast<const AVDOVIMetadata*>(metadata.Data()));
    // Hades: or mapped to SDR, for an output that takes no HDR10
    const bool sdr =
        m_convertMapping.enabled && m_convertMapping.target == DVBRIDGE_HDR10_TARGET_SDR;
    m_convertInfo = (sdr ? CDVPlaybackInfo::SDR : CDVPlaybackInfo::HDR10) |
                    (fel ? CDVPlaybackInfo::FEL : 0u);
    Layer importedLayer{};
    if (mapped)
    {
      importedLayer.layout = imported.layout;
      importedLayer.width = given->width;
      importedLayer.height = given->height;
      importedLayer.chroma = given->chroma_location;
      for (int i = 0; i < 3; ++i)
        importedLayer.planes[i] = imported.planes[i];
    }
    ReportLayers(base, mapped ? &importedLayer : nullptr, given, mapped ? imported.mapping : nullptr,
                 !given && layerNotDecoded, unused, metadata);
    if (!m_converted++)
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision reconstructed for output {}: base {}x{}{}, {}, into "
                "{}x{} of a {}x{} output; {}",
                sdr ? "as SDR (mapped to an output that takes no HDR10)" : "as HDR10", base.width,
                base.height, DescribeLayerSize(base.width, base.height, layerWidth, layerHeight),
                fel       ? "with the residual of its enhancement layer"
                : omitted ? "without the residual of its enhancement layer, which is missing"
                : !layered && layerNotDecoded
                    ? "with an enhancement layer that carries no residual and is not decoded"
                : layered || unused ? "with an enhancement layer that carries no residual"
                                    : "no enhancement layer",
                view.dst_width, view.dst_height, width, height,
                DescribeMetadata(metadata.Data()));
  }
  if (layered)
    dvbridge_gl_frame_release(&el);
  if (mapped)
    dvbridge_dmabuf_release(&imported);
  dvbridge_gl_frame_release(&bl);
  if (!drawn)
  {
    m_convertDrawn = false;
    // Hades: why, for the log (its metadata, or the rest)
    const char* refused = dvbridge_render_refused(m_renderer);
    LogWhy(NOT_CONVERTED, refused ? refused : dvbridge_render_not_drawn(m_renderer));
    // libplacebo keeps what failed turned off until its errors are reset
    m_convertFailed += again ? 0 : 1;
    dvbridge_renderer_recover(m_renderer);
    return Fail("metadata-validation-or-reconstruction");
  }
  if (m_failures.Count())
    m_failures.Reset();
  m_convertPath = m_convertRequest;
  m_convertCopied = false;
  m_convertDrawn = true;
  // (Hades: nor one drawn again to be shown again)
  m_convertDrawnNow = !repeat && !dvbridge_render_reused(m_renderer);
  return true;
}

bool CDVBridgeGLES::PreparePlain(const Layer& base,
                                 const dvbridge_plain& plain,
                                 dvbridge_view view,
                                 int width,
                                 int height,
                                 unsigned int serial)
{
  // The same picture for the same place again: the texture holds it (as PrepareConversion())
  ConversionPath path = ConversionPath::MAPPED;
  if (!m_convertMapping.enabled)
  {
    if (plain.sdr == DVBRIDGE_PLAIN_HDR)
      path = plain.hlg ? ConversionPath::UPSCALED_HLG : ConversionPath::UPSCALED_PQ;
    else
      path = plain.sdr_container == DVBRIDGE_PLAIN_PRIM_BT2020 ? ConversionPath::UPSCALED_SDR_2020
                                                                : ConversionPath::UPSCALED_SDR_709;
  }
  RequestConversion(base.video, path);
  const bool again = serial != 0 && serial == m_convertSerial && width == m_convertAskedWidth &&
                     height == m_convertAskedHeight && SameView(view, m_convertAsked) &&
                     base.view == m_convertAskedEye;
  m_convertDrawnNow = false;
  // (Hades: one that was drawn at once, as in PrepareConversion())
  const bool repeat = again && m_convertDrawn && m_convertPath == m_convertRequest;
  if (repeat)
    m_convertWay.Repeated();
  if (repeat && !m_convertAtOnce)
    return true;
  SamplePasses();
  m_convertSerial = serial;
  m_convertAsked = view;
  m_convertAskedEye = base.view;
  m_convertAskedWidth = width;
  m_convertAskedHeight = height;
  // A failed import leaves the other path's picture intact for this serial.
  m_convertDrawn = again && m_convertDrawn;
  if (!m_conversion || !m_renderer)
  {
    m_plainFailed += again ? 0 : 1;
    return Fail("renderer-missing");
  }
  if (m_convertSdrRefused)
  {
    m_plainFailed += again ? 0 : 1;
    return Fail("sdr-mapping-not-valid");
  }
  const CKeptGLState kept;
  TakeStaleGLErrors("an HDR picture is mapped");
  dvbridge_gl_frame bl{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes,
                                base.chroma))
  {
    m_plainFailed += again ? 0 : 1;
    return Fail("plain-picture-import");
  }
  // Hades: named by its serial, as in PrepareConversion()
  dvbridge_render_set_picture(m_renderer, serial);
  const bool drawn =
      DrawConversion(again, serial, width, height,
                     [&] { return dvbridge_render_plain(m_renderer, &bl.frame, &plain, view, width, height); });
  LogNotes();
  dvbridge_gl_frame_release(&bl);
  if (repeat && drawn)
    ++m_convertedForRepeat;
  if (!drawn)
  {
    m_convertDrawn = false;
    LogWhy(NOT_MAPPED, dvbridge_render_not_drawn(m_renderer));
    m_plainFailed += again ? 0 : 1;
    dvbridge_renderer_recover(m_renderer);
    return Fail("plain-picture-mapping");
  }
  m_convertView = view;
  m_convertWidth = width;
  m_convertHeight = height;
  // (nothing of Dolby Vision for the player information)
  m_convertInfo = 0;
  if (repeat)
    return true;
  if (!m_plainMapped++)
    CLog::Log(LOGINFO,
              "DVBridge: an {} picture mapped to {}: {}x{}, its mastering display {} to {} cd/m2, "
              "its light {} (largest) and {} (average) cd/m2 (0: not known), into {}x{} of a {}x{} "
              "output",
              plain.hlg ? "HLG" : plain.hdr10plus.present ? "HDR10+" : "HDR10",
              m_convertMapping.target == DVBRIDGE_HDR10_TARGET_SDR
                  ? std::string("SDR")
                  : StringUtils::Format("the display ({:.0f} cd/m2)", m_convertMapping.peak),
              base.width, base.height, plain.min_luma, plain.max_luma, plain.max_cll,
              plain.max_fall, view.dst_width, view.dst_height, width, height);
  if (m_failures.Count())
    m_failures.Reset();
  m_convertPath = m_convertRequest;
  m_convertCopied = false;
  m_convertDrawn = true;
  m_convertDrawnNow = !dvbridge_render_reused(m_renderer);
  return true;
}

bool CDVBridgeGLES::DrawAside(const Layer& base,
                              const AVFrame* enhancement,
                              const CDVMetadataBuffer* metadata,
                              const dvbridge_plain* plain,
                              dvbridge_view view,
                              int width,
                              int height,
                              const dvbridge_hdr10_mapping* mapping,
                              AsidePicture& picture)
{
  picture = AsidePicture{};
  if (!m_gl || !m_renderer || (metadata ? !metadata->Data() : !plain) || width <= 0 || height <= 0)
    return false;
  dvbridge_renderer*& aside = m_aside[mapping ? 1 : 0];
  if (!aside)
  {
    // (its pictures kept as 10-bit codes in full range: what the analyser reads, a quarter of the
    // memory of floats)
    aside = dvbridge_renderer_create_hdr10(m_gl->gpu, m_log);
    if (aside && !dvbridge_render_hdr10_store(aside, 1023, false))
    {
      dvbridge_renderer_destroy(aside);
      aside = nullptr;
    }
    if (!aside)
      return false;
  }
  // Kodi goes on drawing its frame after this
  const CKeptGLState kept;
  TakeStaleGLErrors("a picture is drawn aside for the video analyser");
  dvbridge_gl_frame bl{}, el{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes,
                                base.chroma))
    return false;
  // the enhancement layer as PrepareConversion() takes it: one whose residual the metadata does not
  // reconstruct is not imported, and one that cannot be had is left out
  dvbridge_dmabuf imported{};
  bool mappedLayer = false;
  bool layered = false;
  double elPts = std::numeric_limits<double>::quiet_NaN();
  if (metadata && enhancement)
  {
    dvbridge_color residual{};
    const bool unused =
        dvbridge_map_color(&residual, metadata->Data(), metadata->Size(), true, nullptr) &&
        !residual.dovi.nlq_active;
    if (!unused)
    {
      if (!m_layerCache)
        m_layerCache = dvbridge_dmabuf_cache_create();
      mappedLayer = dvbridge_dmabuf_import_cached(m_layerCache, &imported, enhancement);
      if (mappedLayer)
        layered = dvbridge_gl_frame_import(&el, m_gl->gpu, imported.layout, enhancement->width,
                                           enhancement->height, imported.planes,
                                           enhancement->chroma_location);
      if (layered)
      {
        bl.frame.enhancement_layer = &el.frame;
        elPts = static_cast<double>(enhancement->pts);
      }
    }
  }
  // (the transfer of its base layer, as PrepareConversion() sets it on the bridge's renderer)
  if (metadata)
    dvbridge_render_set_base_transfer(aside, base.baseTransfer);
  const bool drawn = dvbridge_render_aside(
      aside, m_renderer, &bl.frame, metadata ? metadata->Data() : nullptr,
      metadata ? metadata->Size() : 0, metadata ? nullptr : plain, base.pts, elPts, mapping, view,
      width, height);
  if (layered)
    dvbridge_gl_frame_release(&el);
  if (mappedLayer)
    dvbridge_dmabuf_release(&imported);
  dvbridge_gl_frame_release(&bl);
  const pl_tex texture = drawn ? dvbridge_render_hdr10_texture(aside) : nullptr;
  if (!texture)
  {
    // (libplacebo keeps what failed turned off until its errors are reset)
    dvbridge_renderer_recover(aside);
    return false;
  }
  picture.texture = pl_opengl_unwrap(m_gl->gpu, texture, nullptr, nullptr, nullptr);
  picture.width = texture->params.w;
  picture.height = texture->params.h;
  return picture.texture != 0;
}

void CDVBridgeGLES::DropAside()
{
  for (dvbridge_renderer*& aside : m_aside)
  {
    if (aside && m_gl)
      TakeStaleGLErrors("the pictures drawn aside for the video analyser are let go");
    dvbridge_renderer_destroy(aside);
    aside = nullptr;
  }
}

void CDVBridgeGLES::SetLuts(const dvbridge_lut_chain* chain, bool half)
{
  // (by their values too: a step freed and another made may be at the same address)
  const uint64_t signature = dvbridge_lut_chain_signature(chain);
  half = half && signature != 0;
  if (signature == m_lutSignature && half == m_lutHalf &&
      (!signature || std::equal(std::begin(chain->part), std::end(chain->part), std::begin(m_luts.part))))
    return;
  m_luts = signature ? *chain : dvbridge_lut_chain{};
  m_lutSignature = signature;
  m_lutHalf = half;
  if (m_renderer)
  {
    dvbridge_render_set_luts(m_renderer, &m_luts);
    dvbridge_render_set_lut_half(m_renderer, half);
  }
  // a picture that is asked for again is drawn again, with them or without them
  m_convertSerial = 0;
}

void CDVBridgeGLES::SetSharpness(float strength, const std::array<float, 3>& luma)
{
  m_sharpness = strength;
  m_sharpnessLuma = luma;
}

void CDVBridgeGLES::SetChromaEdges(bool on)
{
  if (on == m_chromaEdges)
    return;
  m_chromaEdges = on;
  if (m_renderer)
    dvbridge_render_set_chroma_edges(m_renderer, on);
  // a picture that is asked for again is drawn again, with it or without it
  m_convertSerial = 0;
}

bool CDVBridgeGLES::SetUpscaler(int method, std::string& why)
{
  why.clear();
  if (method == m_upscaler.method)
    return true; // (loaded, or none asked for and none set)
  // (Hades, V11: the bridge of native output too, for native Dolby Vision)
  if (!m_renderer || !m_gl)
  {
    why = "the bridge that draws the pictures is not set up";
    return method == DVBRIDGE_UPSCALE_OFF;
  }
  // (libplacebo makes the textures of the shaders, the look-up table of RAVU among them, while it
  // reads them: the GL state of Kodi's frame is kept)
  const CKeptGLState kept;
  dvbridge_render_set_upscaler(m_renderer, nullptr);
  dvbridge_upscale_free(&m_upscaler);
  // The cached picture was drawn with the old shaders. Redraw it even when the new
  // choice is Off or its shaders cannot be loaded, including while paused.
  m_convertSerial = 0;
  if (method == DVBRIDGE_UPSCALE_OFF)
    return true;
  const std::string folder =
      CSpecialProtocol::TranslatePath("special://xbmc/system/hades/upscalers");
  char text[512] = {};
  TakeStaleGLErrors("the upscaler is loaded");
  if (!dvbridge_upscale_load(&m_upscaler, m_gl->gpu, method, folder.c_str(), text, sizeof(text)))
  {
    why = text;
    return false;
  }
  dvbridge_render_set_upscaler(m_renderer, &m_upscaler);
  CLog::Log(LOGINFO, "DVBridge: upscaler {} loaded from {} ({} shader file(s))",
            dvbridge_upscale_name(method), folder, m_upscaler.num_hooks);
  return true;
}

void CDVBridgeGLES::ConversionNotShown()
{
  CDVPlaybackInfo::presented.store(0);
}

bool CDVBridgeGLES::CopyConversion(unsigned int framebuffer,
                                   int width,
                                   int height,
                                   bool limited,
                                   const dvbridge_gl_rect* area,
                                   int shiftX,
                                   int shiftY)
{
  // The picture just reconstructed, or the one before it when this one was not: the engine keeps
  // the last whole one, at its place (Hades: also when the draw of this one failed halfway; none
  // only where the GPU did not give the engine a second picture to draw into).
  // A substitute must belong to this path and movie. A texture whose first copy
  // failed has no matching packet in the player and cannot stand in for a later one.
  if (m_convertPath != m_convertRequest || (!m_convertDrawn && !m_convertCopied))
    return false;
  // Hades: or it was drawn into that framebuffer already, at its place (SetConversionTarget())
  if (m_convertAtOnce)
  {
    if (!m_convertDrawn || framebuffer != m_convertFramebuffer || shiftX || shiftY)
      return false;
    m_convertCopied = true;
    CDVPlaybackInfo::presented.store(m_convertInfo);
    return true;
  }
  const pl_tex picture = m_renderer ? dvbridge_render_hdr10_last(m_renderer) : nullptr;
  if (!picture || !m_copier || width != m_convertWidth || height != m_convertHeight)
    return false;
  const unsigned int texture = pl_opengl_unwrap(m_gl->gpu, picture, nullptr, nullptr, nullptr);
  // Hades: within the pixels of the video in this frame, and what of them it does not cover black
  // (Hades: moved by the shift, where it is given: the right eye of a split window)
  const dvbridge_gl_rect place{m_convertView.dst_x, m_convertView.dst_y, m_convertView.dst_width,
                               m_convertView.dst_height};
  const dvbridge_gl_rect moved{place.x + shiftX, place.y + shiftY, place.width, place.height};
  // Hades: sharpened, where it is asked for (SetSharpness()); of this copy alone
  dvbridge_gl_copier_sharpen(m_copier, m_sharpness, m_sharpnessLuma.data());
  // Hades: one kept as the pixels of the window is put there as it is; its place in the frame is its own (moved, it is
  // kept as values: SetConversionTarget())
  const bool copied =
      texture && m_convertCodes == 2
          ? !shiftX && !shiftY &&
                dvbridge_gl_copier_put(m_copier, texture, framebuffer, width, height, &place, area ? area : &moved,
                                       true, &m_convertForm)
      : texture && dvbridge_gl_copy_moved(m_copier, texture, framebuffer, width, height, &place,
                                        area ? area : &moved, shiftX, shiftY, true, limited);
  dvbridge_gl_copier_sharpen(m_copier, 0.0f, nullptr);
  if (!copied)
    return false;
  // the picture is in the frame that goes out next
  m_convertCopied = true;
  CDVPlaybackInfo::presented.store(m_convertInfo);
  return true;
}

bool CDVBridgeGLES::ConversionPicture(unsigned int& texture,
                                      int& width,
                                      int& height,
                                      dvbridge_view& place) const
{
  const pl_tex picture = m_renderer ? dvbridge_render_hdr10_last(m_renderer) : nullptr;
  // (Hades: not one kept as the pixels of the window: its values are not in it)
  if (!picture || !m_gl || m_convertCodes == 2)
    return false;
  texture = pl_opengl_unwrap(m_gl->gpu, picture, nullptr, nullptr, nullptr);
  width = m_convertWidth;
  height = m_convertHeight;
  place = m_convertView;
  return texture != 0;
}

void CDVBridgeGLES::LogConversion() const
{
  if (m_plainMapped || m_plainFailed)
    CLog::Log(LOGINFO, "DVBridge: {} HDR pictures were mapped to {}; {} could not be",
              m_plainMapped,
              m_convertMapping.target == DVBRIDGE_HDR10_TARGET_SDR ? "SDR" : "the display",
              m_plainFailed);
  if (m_converted || m_convertFailed)
    CLog::Log(LOGINFO,
              "DVBridge: {} pictures were reconstructed for output {}, {} of them with the "
              "residual of their enhancement layer, {} composed by libplacebo's reshaping (not as "
              "ETSI GS CCM 001 composes them); {} could not be",
              m_converted,
              m_convertMapping.enabled && m_convertMapping.target == DVBRIDGE_HDR10_TARGET_SDR
                  ? "as SDR"
                  : "as HDR10",
              m_convertedFel, m_convertedReshaped, m_convertFailed);
  if (m_convertedAtOnce)
    CLog::Log(LOGINFO,
              "DVBridge: {} of those pictures were drawn at once into the window, {} of them drawn again to be shown "
              "again",
              m_convertedAtOnce, m_convertedForRepeat);
}

void CDVBridgeGLES::SetConversionTarget(unsigned int framebuffer, bool limited, int codeBits, bool form)
{
  dvbridge_gl_copier_code_bits(m_copier, codeBits);
  // Hades: limited range has a place for what an SDR or HLG picture has above white and below black: Kodi's own
  // shaders send it, and so do the pictures drawn as they are with an upscaler
  dvbridge_gl_copier_headroom(m_copier, limited);
  if (!m_renderer)
    return;
  dvbridge_render_set_headroom(m_renderer, limited);
  const int levels = dvbridge_gl_copy_levels(framebuffer);
  m_convertFramebuffer = framebuffer;
  // Hades: as the pixels of the window, where nothing needs their values (the sharpness, set before this, does), nor
  // an upscaler's shaders draw them
  dvbridge_gl_copy_form wanted{};
  if (form && m_convertWay.Usable() && m_sharpness <= 0.0f && m_upscaler.method == DVBRIDGE_UPSCALE_OFF &&
      dvbridge_gl_copier_form(m_copier, levels, limited, &wanted) &&
      dvbridge_render_hdr10_form(m_renderer, &wanted, true))
  {
    if (m_convertCodes == 2 && wanted.levels == m_convertForm.levels && wanted.range == m_convertForm.range &&
        wanted.noise == m_convertForm.noise)
      return;
    CLog::Log(LOGINFO, "DVBridge: pictures for output as HDR10 or SDR are made as the pixels of the window: {}, {} range{}",
              levels > 0 ? std::to_string(levels + 1) + " levels" : std::string("floating point"),
              limited ? "limited" : "full", wanted.noise ? ", dithered" : "");
    m_convertForm = wanted;
    m_convertWindowLevels = levels;
    m_convertCodes = 2;
    m_convertAtOnce = false;
    m_convertWay.Restart();
    m_convertSerial = 0;
    return;
  }
  dvbridge_render_hdr10_form(m_renderer, nullptr, false);
  // (Hades: as values where the copy sharpens them: rounded once, after it)
  const int codes =
      dvbridge_render_hdr10_store(m_renderer, m_sharpness > 0.0f ? 0 : levels, limited) ? 1 : 0;
  if (codes == m_convertCodes)
    return;
  CLog::Log(LOGINFO,
            "DVBridge: pictures for output as HDR10 are kept {} (the window: {}, {} range{})",
            codes ? "as the codes of 10 bits it is written with, in a texture of 10 bits"
                  : "as floating-point values",
            levels > 0 ? std::to_string(levels + 1) + " levels"
            : levels == 0 ? std::string("floating point")
                          : std::string("not one a picture is copied to"),
            limited ? "limited" : "full", m_sharpness > 0.0f ? "; sharpened as they are copied" : "");
  m_convertCodes = codes;
  m_convertAtOnce = false;
  // a picture that is asked for again is drawn again, in this form
  m_convertSerial = 0;
}

void CDVBridgeGLES::SetConversionMapping(const dvbridge_hdr10_mapping& mapping)
{
  // (Hades: every value of the mapping: the trims of "leave out the trims" were left out of this
  // comparison, and a change of that setting alone kept the pictures on the old pass)
  const bool same = m_convertMappingSet && dvbridge_hdr10_mapping_same(&mapping, &m_convertMapping);
  if (same || !m_renderer)
    return;
  // A prior picture is still useful after a brightness adjustment, but its
  // pixels cannot be repeated in a different transfer or color container.
  if (mapping.enabled != m_convertMapping.enabled || mapping.target != m_convertMapping.target ||
      mapping.gamut != m_convertMapping.gamut)
    m_convertCopied = false;
  m_convertMappingSet = true;
  m_convertMapping = mapping;
  m_convertSdrRefused = false;
  // (the window gives only a valid one: one that were not would be drawn as mastered)
  if (!dvbridge_render_hdr10_mapping(m_renderer, &mapping))
  {
    // Hades: ... except one to SDR, which nothing is drawn without: a picture as mastered (PQ) on
    // an SDR output is no picture either (PrepareConversion() refuses every one)
    m_convertSdrRefused = mapping.enabled && mapping.target == DVBRIDGE_HDR10_TARGET_SDR;
    m_convertMapping.enabled = false;
    Fail("hdr10-mapping-not-valid");
  }
  // a picture that is asked for again is drawn again, with this mapping
  m_convertSerial = 0;
}

bool CDVBridgeGLES::ConversionOutputSdr(const VideoPicture& picture, VideoPicture& output)
{
  output.SetParams(picture);
  output.color_transfer = AVCOL_TRC_BT709;
  output.color_primaries = AVCOL_PRI_BT709;
  output.color_space = AVCOL_SPC_BT709;
  // (the depth of the stream: the output is made as deep as Kodi makes it for its base layer)
  output.hasDisplayMetadata = false;
  output.displayMetadata = {};
  output.hasLightMetadata = false;
  output.lightMetadata = {};
  return true;
}

bool CDVBridgeGLES::ConversionOutputAdapted(const VideoPicture& picture,
                                            VideoPicture& output,
                                            const dvbridge_hdr10_mapping& mapping)
{
  if (!mapping.enabled || mapping.target != DVBRIDGE_HDR10_TARGET_HDR10 || !(mapping.peak > 0))
    return false;
  output.SetParams(picture);
  output.hdr10PlusVsif.reset();
  const double mdl = picture.hasDisplayMetadata && picture.displayMetadata.has_luminance &&
                             picture.displayMetadata.max_luminance.den
                         ? av_q2d(picture.displayMetadata.max_luminance)
                         : 0.0;
  const double cll = picture.hasLightMetadata ? picture.lightMetadata.MaxCLL : 0.0;
  // (the peak the curve maps from, as libplacebo takes it: the mastering display's, else MaxCLL)
  const double from = mdl > 0 ? mdl : cll;
  const double peak = mapping.peak;
  if (from > peak)
  {
    output.hasDisplayMetadata = true;
    output.displayMetadata.has_luminance = 1;
    output.displayMetadata.max_luminance = av_make_q(static_cast<int>(std::lround(peak)), 1);
    if (!picture.hasDisplayMetadata || !picture.displayMetadata.has_luminance)
      output.displayMetadata.min_luminance = av_make_q(0, 1);
    output.hasLightMetadata = true;
    output.lightMetadata.MaxCLL =
        static_cast<unsigned>(cll > 0 && cll < peak ? cll : std::lround(peak));
    output.lightMetadata.MaxFALL = 0;
  }
  float xy[8];
  // (Hades: or the display's own, as the user measured them)
  if (dvbridge_hdr10_gamut_xy(mapping.gamut, xy) || dvbridge_hdr10_custom_xy(&mapping, xy))
  {
    const auto q = [](float v) { return av_make_q(static_cast<int>(std::lround(v * 50000)), 50000); };
    output.hasDisplayMetadata = true;
    output.displayMetadata.has_primaries = 1;
    for (int i = 0; i < 3; ++i)
    {
      output.displayMetadata.display_primaries[i][0] = q(xy[2 * i]);
      output.displayMetadata.display_primaries[i][1] = q(xy[2 * i + 1]);
    }
    output.displayMetadata.white_point[0] = q(xy[6]);
    output.displayMetadata.white_point[1] = q(xy[7]);
  }
  CLog::Log(LOGINFO,
            "DVBridge: the HDR10 output of a picture adapted to the display: {} (the curve maps "
            "from {:.0f} cd/m2), the primaries of the gamut it is mapped into, no HDR10+",
            from > peak ? StringUtils::Format("mastering display {:.0f} cd/m2 and MaxCLL {} told, "
                                              "MaxFALL not known",
                                              peak, output.lightMetadata.MaxCLL)
                        : std::string("its luminance as the video gives it (it is not above the "
                                      "display's)"),
            from);
  return true;
}

bool CDVBridgeGLES::ConversionOutput(const VideoPicture& picture,
                                     VideoPicture& output,
                                     const dvbridge_hdr10_mapping* mapping)
{
  // Hades: a picture mapped to SDR is no HDR10 one
  if (mapping && mapping->enabled && mapping->target == DVBRIDGE_HDR10_TARGET_SDR)
    return ConversionOutputSdr(picture, output);
  output.SetParams(picture);
  output.color_transfer = AVCOL_TRC_SMPTE2084;
  output.color_primaries = AVCOL_PRI_BT2020;
  output.color_space = AVCOL_SPC_BT2020_NCL;
  output.colorBits = 10;
  if (!output.hasDisplayMetadata)
    output.displayMetadata = {};
  // What the stream says of its light levels and of the luminance of its mastering display, it
  // says of its base layer, which is another picture: of this one they are what its Dolby
  // Vision metadata gives, and not known where that gives none.
  output.hasLightMetadata = false;
  output.lightMetadata = {};
  output.displayMetadata.has_luminance = 0;
  // (a function has the name of the structure too, which hides it in C++)
  struct dvbridge_hdr10_static fixed{};
  if (mapping && mapping->enabled)
  {
    // Hades: mapped to the display: what describes the picture that is sent then
    if (!picture.doviMetadata.Data() ||
        !dvbridge_hdr10_static_mapped(&fixed, picture.doviMetadata.Data(),
                                      picture.doviMetadata.Size(), mapping))
      return picture.doviMetadata.Data() != nullptr;
    float xy[8];
    if (dvbridge_hdr10_gamut_xy(mapping->gamut, xy) || dvbridge_hdr10_custom_xy(mapping, xy))
    {
      // in the units of the HDR10 metadata (0.00002), as the SEI carries them
      const auto q = [](float v) { return av_make_q(static_cast<int>(std::lround(v * 50000)), 50000); };
      output.displayMetadata.has_primaries = 1;
      for (int i = 0; i < 3; ++i)
      {
        output.displayMetadata.display_primaries[i][0] = q(xy[2 * i]);
        output.displayMetadata.display_primaries[i][1] = q(xy[2 * i + 1]);
      }
      output.displayMetadata.white_point[0] = q(xy[6]);
      output.displayMetadata.white_point[1] = q(xy[7]);
    }
    output.hasDisplayMetadata = true;
    output.displayMetadata.has_luminance = 1;
    output.displayMetadata.max_luminance = av_make_q(static_cast<int>(fixed.max_luminance), 1);
    output.displayMetadata.min_luminance = av_make_q(static_cast<int>(fixed.min_luminance), 10000);
    output.hasLightMetadata = true;
    output.lightMetadata.MaxCLL = fixed.max_cll;
    output.lightMetadata.MaxFALL = fixed.max_fall;
    CLog::Log(LOGINFO,
              "DVBridge: the HDR10 output of a reconstructed Dolby Vision picture mapped to the "
              "display: mastering display {} to {} cd/m2 (the black of the source, the peak of "
              "the display), primaries of the display's gamut, MaxCLL {}, MaxFALL not known",
              static_cast<double>(fixed.min_luminance) / 10000.0, fixed.max_luminance,
              fixed.max_cll);
    return true;
  }
  if (!picture.doviMetadata.Data() ||
      !dvbridge_hdr10_static(&fixed, picture.doviMetadata.Data(), picture.doviMetadata.Size()))
    return picture.doviMetadata.Data() != nullptr;
  output.hasDisplayMetadata = true;
  output.displayMetadata.has_luminance = 1;
  output.displayMetadata.max_luminance = av_make_q(static_cast<int>(fixed.max_luminance), 1);
  output.displayMetadata.min_luminance = av_make_q(static_cast<int>(fixed.min_luminance), 10000);
  output.hasLightMetadata = fixed.max_cll != 0 || fixed.max_fall != 0;
  output.lightMetadata.MaxCLL = fixed.max_cll;
  output.lightMetadata.MaxFALL = fixed.max_fall;
  CLog::Log(LOGINFO,
            "DVBridge: the HDR10 output of a reconstructed Dolby Vision picture: mastering "
            "display {} to {} cd/m2 ({}), MaxCLL {} MaxFALL {}",
            static_cast<double>(fixed.min_luminance) / 10000.0, fixed.max_luminance,
            fixed.level6 ? "level 6 of the metadata" : "the range of the source", fixed.max_cll,
            fixed.max_fall);
  return true;
}

bool CDVBridgeGLES::Presented(bool success)
{
  const bool committed = success && m_prepared && m_packed && dvbridge_render_commit(m_renderer);
  if (committed)
    KeepCm40Decision();
  CDVPlaybackInfo::presented.store(committed ? m_pendingInfo : 0);
  if (committed && m_pendingDetail.valid)
  {
    if (m_presentedDetail.valid &&
        !std::equal(std::begin(m_pendingDetail.l1), std::end(m_pendingDetail.l1),
                    std::begin(m_presentedDetail.l1)))
      m_l1Changes++;
    m_presentedDetail = m_pendingDetail;
  }
  m_pendingDetail = {};
  if (committed && m_failures.Count())
  {
    CLog::Log(LOGDEBUG, "DVBridge: rendering recovered previous_failures={}", m_failures.Count());
    m_failures.Reset();
  }
  if (!committed)
  {
    // Hades: libplacebo's errors and cache only. The metadata goes on from the last presented
    // frame, which this one never changed: a reset here restarted the metadata id and gave the
    // next frame a scene cut (scene_refresh_flag) of its own. The frame that was not shown is a
    // gap that the next presented frame refreshes the scene for when it is longer than 1.5 frames.
    TakeStaleGLErrors("the renderer recovers after a frame that was not shown");
    dvbridge_renderer_recover(m_renderer);
  }
  m_prepared = m_packed = false;
  m_direct = false;
  return committed;
}
