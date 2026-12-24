/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/DVMetadataBuffer.h"
#include "utils/DVBridgeDiagnosticState.h"

#include <atomic>

extern "C"
{
#include "dvbridge_gl_frame.h"
#include "dvbridge_gl_pack.h"
#include "dvbridge_render.h"
#include "dvbridge_dmabuf.h"
}

class CDVBridgeGLES
{
public:
  struct Layer
  {
    dvbridge_gl_layout layout;
    int width;
    int height;
    dvbridge_gl_plane planes[3];
    double pts;
  };

  CDVBridgeGLES() = default;
  ~CDVBridgeGLES();
  CDVBridgeGLES(const CDVBridgeGLES&) = delete;
  CDVBridgeGLES& operator=(const CDVBridgeGLES&) = delete;

  bool Initialize(bool allowSoftware = false);
  void Reset();
  bool Prepare(const Layer& base, const Layer* enhancement,
               const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked = false);
  bool PrepareHardware(const Layer& base, const AVFrame* enhancement,
                       const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked = false);
  unsigned int GetPQTexture() const;
  unsigned int GetPQFramebuffer();
  //! The prepared frame is in the PQ texture (full-precision path), so it can take overlays;
  //! a directly packed frame has no PQ picture to draw into.
  bool Composable() const { return m_prepared && !m_direct; }
  //! The prepared frame was drawn directly into the output
  bool Direct() const { return m_prepared && m_direct; }
  //! The prepared frame was drawn with the residual of its enhancement layer
  bool PreparedResidual() const { return m_pendingDetail.fel; }
  /*!
   * \brief What the work of preparing a frame depends on, from its metadata, before it is prepared
   * \param enhancement the frame comes with a picture of its enhancement layer
   * \param[out] l5 the level 5 offsets (left, right, top, bottom; -1 when the metadata has none)
   * \param[out] residual the residual of the enhancement layer is drawn, if that picture can be
   *             used (PreparedResidual() says whether it was)
   * \return false when the metadata cannot be used: the frame is not prepared with it either
   */
  static bool Foresee(const CDVMetadataBuffer& metadata,
                      bool enhancement,
                      int l5[4],
                      bool& residual);

  //! What the last presented Dolby Vision frame carried, for the player information.
  struct PresentedDetail
  {
    bool valid = false;
    bool enhancement = false; //!< an enhancement layer was decoded (FEL or MEL)
    bool fel = false; //!< the enhancement layer reconstructs residuals (NLQ active)
    bool felWithoutLayer = false; //!< FEL drawn without its residual (layer resynchronizing)
    bool cm4 = false; //!< content mapping v4.0 levels are present
    int l1[3] = {-1, -1, -1}; //!< L1 min, avg, max as 12-bit PQ codes; -1 when absent
    int l2Trims = 0;
    int l5[4] = {-1, -1, -1, -1}; //!< L5 left, right, top, bottom offsets
    int l6[2] = {-1, -1}; //!< L6 MaxCLL, MaxFALL in cd/m2
  };
  const PresentedDetail& GetPresentedDetail() const { return m_presentedDetail; }
  //! Presented frames whose L1 differed from the previous presented frame, since the last call.
  unsigned int TakeL1Changes();
  bool Pack(unsigned int framebuffer, int width, int height, bool flipY);
  bool Presented(bool success);

private:
  bool Fail(const char* stage);
  void LogEarlyMask(bool packed);
  DVBRIDGE::DiagnosticFailures m_failures;
  bool m_reportedFrame{false};
  // All methods, including destruction, require the owning GL context/thread.
  pl_log m_log = nullptr; //!< libplacebo's warnings and errors, into Kodi's log
  std::atomic<unsigned int> m_logMessages{0}; //!< libplacebo messages of this renderer
  pl_opengl m_gl = nullptr;
  dvbridge_renderer* m_renderer = nullptr;
  dvbridge_gl_packer* m_packer = nullptr;
  pl_tex m_scanout = nullptr;
  bool m_direct = false;
  bool m_directUsable = true;
  unsigned int m_directFailures = 0; //!< packed-path failures on frames the float path drew
  //! the highest dvbridge_render_early_mask() seen, without and with packing, for the log
  int m_earlyMask[2] = {0, 0};
  bool m_prepared = false;
  bool m_packed = false;
  PresentedDetail m_pendingDetail;
  PresentedDetail m_presentedDetail;
  unsigned int m_l1Changes = 0;
  unsigned m_pendingInfo = 0;
  unsigned int m_framebuffer = 0;
};
