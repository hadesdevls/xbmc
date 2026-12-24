/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "DVBridgeGLES.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <string_view>
#include "DVBridgeShaders.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include <chrono>
#include <string>
extern "C"
{
#include <libavutil/dovi_meta.h>
#include "dvbridge_placebo.h"
}

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <limits>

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
} // namespace

CDVBridgeGLES::~CDVBridgeGLES()
{
  CDVPlaybackInfo::presented.store(0);
  glDeleteFramebuffers(1, &m_framebuffer);
  dvbridge_gl_packer_destroy(m_packer);
  dvbridge_renderer_destroy(m_renderer);
  if (m_gl)
    pl_tex_destroy(m_gl->gpu, &m_scanout);
  pl_opengl_destroy(&m_gl);
  pl_log_destroy(&m_log);
}

bool CDVBridgeGLES::Fail(const char* stage)
{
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
  m_gl = pl_opengl_create(m_log, &params);
  if (!m_gl)
    return Fail("libplacebo-opengl");
  // GUI alpha blending takes place in the 32F PQ target, before transport packing.
  if (!pl_opengl_has_ext(m_gl, "GL_EXT_float_blend") ||
      !pl_opengl_has_ext(m_gl, "GL_OES_texture_float_linear"))
    return Fail("float-blend-or-float-linear-capability");
  m_renderer = dvbridge_renderer_create(m_gl->gpu, m_log);
  // To measure on hardware what it saves, advancedsettings.xml can turn off the writing of the
  // bars before the reconstruction: <video><dvearlymask>false</dvearlymask></video>
  if (const auto settings = CServiceBroker::GetSettingsComponent();
      settings && !settings->GetAdvancedSettings()->m_videoDVEarlyMask)
  {
    dvbridge_render_allow_early_mask(m_renderer, false);
    CLog::Log(LOGINFO, "DVBridge: the area outside the active picture is written after the "
                       "reconstruction, as advancedsettings.xml asks (dvearlymask)");
  }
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
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  m_packer = dvbridge_gl_packer_create(DVBRIDGE_VERTEX, DVBRIDGE_FRAGMENT);
  CLog::Log(LOGDEBUG,
            "DVBridge: GL initialized renderer={} packer={} packed_scanout={} "
            "rgb_bits={}/{}/{} samples={} linear_encoding={} software_allowed={}",
            m_renderer != nullptr, m_packer != nullptr, m_scanout != nullptr,
            red, green, blue, samples, encoding == GL_LINEAR, allowSoftware);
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
  dvbridge_renderer_reset(m_renderer);
}

bool CDVBridgeGLES::Prepare(const Layer& base, const Layer* enhancement,
                          const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked)
{
  m_prepared = m_packed = false;
  m_direct = false;
  if (!m_renderer || !metadata.Data())
    return Fail("renderer-or-metadata-missing");
  dvbridge_gl_frame bl{}, el{};
  if (!dvbridge_gl_frame_import(&bl, m_gl->gpu, base.layout, base.width, base.height, base.planes))
    return Fail("base-layer-import");
  double elPts = std::numeric_limits<double>::quiet_NaN();
  if (enhancement)
  {
    if (dvbridge_gl_frame_import(&el, m_gl->gpu, enhancement->layout, enhancement->width,
                                 enhancement->height, enhancement->planes))
    {
      bl.frame.enhancement_layer = &el.frame;
      elPts = enhancement->pts;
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
  bool packedFailed = false;
  if (allowPacked && m_directUsable && m_scanout && !geometry.x && !geometry.y &&
      geometry.width == 3840 && geometry.height == 2160)
  {
    m_direct = dvbridge_render_packed(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
                                     base.pts, elPts, geometry, m_scanout, true);
    LogEarlyMask(true);
    if (!m_direct)
    {
      packedFailed = true;
      dvbridge_renderer_reset(m_renderer);
    }
  }
  m_prepared = m_direct || dvbridge_render_rgb(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
                                               base.pts, elPts, geometry);
  if (!m_direct)
    LogEarlyMask(false);
  // Give the packed path up only when it fails on frames that the full-precision path draws: a
  // frame that neither path accepts (its metadata) says nothing about the packed path.
  if (packedFailed && m_prepared && ++m_directFailures >= 3)
  {
    CLog::Log(LOGINFO, "DVBridge: packed render unavailable; retaining full-precision composition path");
    m_directUsable = false;
  }
  else if (m_direct)
    m_directFailures = 0;
  m_pendingInfo = 0;
  if (m_prepared)
  {
    // The renderer has validated all metadata offsets and extension bounds.
    const auto* parsed = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
    // An enhancement surface can also belong to MEL. Report FEL only when
    // the same mapping used by the renderer actually reconstructs residuals.
    const bool omitted = dvbridge_render_residual_omitted(m_renderer);
    dvbridge_color color{};
    const bool fel = enhancement && !omitted &&
                     dvbridge_map_color(&color, metadata.Data(), metadata.Size(), true, nullptr) &&
                     color.dovi.nlq_active;
    m_pendingInfo = CDVPlaybackInfo::HDMI | (fel ? CDVPlaybackInfo::FEL : 0u);
    m_pendingDetail = {};
    m_pendingDetail.valid = true;
    m_pendingDetail.enhancement = enhancement != nullptr;
    m_pendingDetail.fel = fel;
    m_pendingDetail.felWithoutLayer = omitted;
    for (int i = 0; i < parsed->num_ext_blocks; ++i)
    {
      const auto* ext = av_dovi_get_ext(parsed, i);
      const auto level = ext->level;
      if (level == 3 || level == 8 || level == 9 || level == 10 || level == 11 || level == 254)
        m_pendingInfo |= CDVPlaybackInfo::CM4;
      if (level == 1)
      {
        m_pendingDetail.l1[0] = ext->l1.min_pq;
        m_pendingDetail.l1[1] = ext->l1.avg_pq;
        m_pendingDetail.l1[2] = ext->l1.max_pq;
      }
      else if (level == 2)
        m_pendingDetail.l2Trims++;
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
    m_pendingDetail.cm4 = (m_pendingInfo & CDVPlaybackInfo::CM4) != 0;
    if (!m_reportedFrame)
    {
      CLog::Log(LOGDEBUG,
                "DVBridge: first prepared frame base={}x{} layout={} enhancement={} "
                "fel={} cm4={} metadata_bytes={} geometry={},{},{}x{} path={}",
                base.width, base.height, static_cast<int>(base.layout), enhancement != nullptr,
                fel, (m_pendingInfo & CDVPlaybackInfo::CM4) != 0, metadata.Size(),
                geometry.x, geometry.y, geometry.width, geometry.height,
                m_direct ? "packed" : "float-composition");
      m_reportedFrame = true;
    }
  }
  dvbridge_gl_frame_release(&el);
  dvbridge_gl_frame_release(&bl);
  if (!m_prepared)
    return Fail("metadata-validation-or-reconstruction");
  return m_prepared;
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
                                  const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked)
{
  m_prepared = m_packed = false;
  if (!enhancement)
    return Prepare(base, nullptr, metadata, geometry, allowPacked);
  dvbridge_dmabuf imported{};
  if (!dvbridge_dmabuf_import(&imported, enhancement))
  {
    // Drawn without the layer (a FEL residual is then omitted and counted) instead of lost.
    const std::string stage =
        std::string("enhancement-dmabuf-import ") + dvbridge_dmabuf_last_error();
    Fail(stage.c_str());
    return Prepare(base, nullptr, metadata, geometry, allowPacked);
  }
  Layer layer{};
  layer.layout = imported.layout;
  layer.width = enhancement->width;
  layer.height = enhancement->height;
  layer.pts = static_cast<double>(enhancement->pts);
  for (int i = 0; i < 3; ++i)
    layer.planes[i] = imported.planes[i];
  bool result = Prepare(base, &layer, metadata, geometry, allowPacked);
  dvbridge_dmabuf_release(&imported);
  return result;
}

bool CDVBridgeGLES::Pack(unsigned int framebuffer, int width, int height, bool flipY)
{
  m_packed = false;
  if (!m_prepared)
    return Fail("pack-without-prepared-frame");
  if (m_direct)
    return m_packed = framebuffer == 0 && width == 3840 && height == 2160 && flipY;
  unsigned int count;
  const auto* packets = dvbridge_packets(dvbridge_render_candidate(m_renderer), &count);
  m_packed = dvbridge_gl_pack(m_packer, GetPQTexture(), framebuffer, width, height,
                             packets, count, flipY);
  if (!m_packed)
    return Fail("transport-packing");
  return m_packed;
}

unsigned int CDVBridgeGLES::TakeL1Changes()
{
  const unsigned int changes = m_l1Changes;
  m_l1Changes = 0;
  return changes;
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

bool CDVBridgeGLES::Presented(bool success)
{
  const bool committed = success && m_prepared && m_packed && dvbridge_render_commit(m_renderer);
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
    dvbridge_renderer_reset(m_renderer);
  m_prepared = m_packed = false;
  m_direct = false;
  return committed;
}
