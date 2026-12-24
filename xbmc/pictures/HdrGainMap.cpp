/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HdrGainMap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
}

#if defined(HAVE_LIBULTRAHDR)
#include <ultrahdr_api.h>
#endif

namespace KODI::PICTURES::HDRGAINMAP
{
namespace
{
// the start of the XMP segment (APP1) and the namespace of the gain map's XMP (Adobe's, as Ultra HDR writes it)
constexpr char XMP_ID[] = "http://ns.adobe.com/xap/1.0/";
constexpr char GAIN_MAP_NS[] = "http://ns.adobe.com/hdr-gain-map/1.0/";
// the start of the APP2 segment of ISO 21496-1 (its URN and a NUL)
constexpr char ISO_ID[] = "urn:iso:std:iso:ts:21496:-1";

bool StartsWith(const uint8_t* p, size_t n, const char* id, size_t idLength)
{
  return n >= idLength && std::memcmp(p, id, idLength) == 0;
}

bool Contains(const uint8_t* p, size_t n, const char* text)
{
  const size_t length = std::strlen(text);
  return n >= length && std::search(p, p + n, text, text + length) != p + n;
}

// the orientation (tag 0x0112, one SHORT) of IFD0 of an EXIF segment's payload; 0 where there is none to read
int ExifOrientation(const uint8_t* p, size_t n)
{
  if (!StartsWith(p, n, "Exif\0\0", 6) || n < 6 + 8)
    return 0;
  const uint8_t* t = p + 6;
  const size_t tn = n - 6;
  bool little;
  if (t[0] == 'I' && t[1] == 'I')
    little = true;
  else if (t[0] == 'M' && t[1] == 'M')
    little = false;
  else
    return 0;
  const auto u16 = [&](size_t o) -> uint32_t
  { return little ? t[o] | (t[o + 1] << 8) : (t[o] << 8) | t[o + 1]; };
  const auto u32 = [&](size_t o) -> uint32_t
  { return little ? u16(o) | (u16(o + 2) << 16) : (u16(o) << 16) | u16(o + 2); };
  if (u16(2) != 42)
    return 0;
  const size_t ifd = u32(4);
  if (ifd < 8 || ifd > tn - 2)
    return 0;
  const uint32_t count = u16(ifd);
  for (uint32_t i = 0; i < count; ++i)
  {
    const size_t e = ifd + 2 + static_cast<size_t>(i) * 12;
    if (e + 12 > tn)
      return 0;
    if (u16(e) != 0x0112)
      continue;
    if (u16(e + 2) != 3 || u32(e + 4) != 1)
      return 0;
    const uint32_t v = u16(e + 8);
    return v >= 1 && v <= 8 ? static_cast<int>(v) : 0;
  }
  return 0;
}

#if defined(HAVE_LIBULTRAHDR)
// ------------------------------------------------------------------------------------------- the colour
using Matrix = std::array<std::array<double, 3>, 3>;

struct Primaries
{
  double rx, ry, gx, gy, bx, by;
};
constexpr double D65_X = 0.3127, D65_Y = 0.3290;
constexpr Primaries BT709{0.640, 0.330, 0.300, 0.600, 0.150, 0.060};
constexpr Primaries DISPLAY_P3{0.680, 0.320, 0.265, 0.690, 0.150, 0.060};
constexpr Primaries BT2020{0.708, 0.292, 0.170, 0.797, 0.131, 0.046};

Matrix Multiply(const Matrix& a, const Matrix& b)
{
  Matrix m{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 3; ++k)
        m[i][j] += a[i][k] * b[k][j];
  return m;
}

Matrix Inverse(const Matrix& m)
{
  const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                     m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                     m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  Matrix r{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
    {
      // the cofactor of m[j][i], over the determinant
      const int a = (j + 1) % 3, b = (j + 2) % 3, c = (i + 1) % 3, d = (i + 2) % 3;
      r[i][j] = (m[a][c] * m[b][d] - m[a][d] * m[b][c]) / det;
    }
  return r;
}

// linear RGB of those primaries (and D65) to CIE XYZ: the primaries' XYZ scaled so that RGB 1, 1, 1 is the white
Matrix RgbToXyz(const Primaries& p)
{
  const auto xyz = [](double x, double y)
  { return std::array<double, 3>{x / y, 1.0, (1 - x - y) / y}; };
  const auto r = xyz(p.rx, p.ry), g = xyz(p.gx, p.gy), b = xyz(p.bx, p.by), w = xyz(D65_X, D65_Y);
  const Matrix c{{{r[0], g[0], b[0]}, {r[1], g[1], b[1]}, {r[2], g[2], b[2]}}};
  const Matrix ci = Inverse(c);
  std::array<double, 3> s{};
  for (int i = 0; i < 3; ++i)
    s[i] = ci[i][0] * w[0] + ci[i][1] * w[1] + ci[i][2] * w[2];
  Matrix m{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      m[i][j] = c[i][j] * s[j];
  return m;
}

Matrix ToBt2020(const Primaries& from)
{
  return Multiply(Inverse(RgbToXyz(BT2020)), RgbToXyz(from));
}

// SMPTE ST 2084 inverse EOTF of a linear light l in [0, 1] of 10000 cd/m2
double PqOetf(double l)
{
  constexpr double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096,
                   c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
  const double p = std::pow(std::clamp(l, 0.0, 1.0), m1);
  return std::pow((c1 + c2 * p) / (1 + c3 * p), m2);
}

// PQ of [0, 1] by a table on the bits of the float: its exponent (2^-24 to 2^0) and the 10 high bits of its mantissa,
// the 13 low bits interpolated linearly (where the value itself is linear); below 2^-24, between PQ(0) and PQ(2^-24)
class CPqTable
{
public:
  CPqTable() : m_table(TABLE_SIZE)
  {
    for (uint32_t k = 0; k < TABLE_SIZE; ++k)
    {
      const double v = std::ldexp(1.0 + (k & 1023) / 1024.0, static_cast<int>(k >> 10) - 24);
      m_table[k] = static_cast<float>(PqOetf(std::min(v, 1.0)));
    }
    m_zero = static_cast<float>(PqOetf(0.0));
  }
  float operator()(float l) const
  {
    if (!(l >= MIN))
      return m_zero + (m_table[0] - m_zero) * (std::max(l, 0.0f) / MIN);
    l = std::min(l, 1.0f);
    uint32_t bits;
    std::memcpy(&bits, &l, sizeof(bits));
    const uint32_t k = (bits >> 13) - BASE;
    const float frac = static_cast<float>(bits & 0x1fff) * (1.0f / 8192);
    return m_table[k] + (m_table[k + 1] - m_table[k]) * frac;
  }

private:
  static constexpr float MIN = 0x1p-24f;
  static constexpr uint32_t BASE = (127 - 24) << 10; // the bits of 2^-24, shifted by 13
  static constexpr uint32_t TABLE_SIZE = (24 << 10) + 2; // up to 2^0, and the one after it
  std::vector<float> m_table;
  float m_zero;
};

// the floats of all half floats (NaN as 0)
class CHalfTable
{
public:
  CHalfTable() : m_table(65536)
  {
    for (uint32_t h = 0; h < 65536; ++h)
    {
      const uint32_t exponent = (h >> 10) & 0x1f, mantissa = h & 0x3ff;
      double v;
      if (exponent == 0)
        v = std::ldexp(static_cast<double>(mantissa), -24);
      else if (exponent == 31)
        v = mantissa ? 0.0 : HUGE_VAL;
      else
        v = std::ldexp(static_cast<double>(mantissa | 0x400), static_cast<int>(exponent) - 25);
      m_table[h] = static_cast<float>((h & 0x8000) ? -v : v);
    }
  }
  float operator()(uint16_t h) const { return m_table[h]; }

private:
  std::vector<float> m_table;
};

// the weight of the gain map that libultrahdr applies for a display of that boost (UltraHdr::applyGainMap(), version
// 2.0.2): 1 where the boost reaches the alternate rendition's, else the place of its log2 between the two headrooms,
// in [0, 1]
double AppliedWeight(const uhdr_gainmap_metadata_t& m, float boost)
{
  const float display = std::min(boost, m.hdr_capacity_max);
  if (display == m.hdr_capacity_max)
    return 1.0;
  const double w = (std::log2(static_cast<double>(display)) - std::log2(static_cast<double>(m.hdr_capacity_min))) /
                   (std::log2(static_cast<double>(m.hdr_capacity_max)) -
                    std::log2(static_cast<double>(m.hdr_capacity_min)));
  return std::clamp(w, 0.0, 1.0);
}

bool Failed(const uhdr_error_info_t& error, const char* what, std::string& why)
{
  if (error.error_code == UHDR_CODEC_OK)
    return false;
  why = std::string(what) + ": " +
        (error.has_detail ? std::string(error.detail, strnlen(error.detail, sizeof(error.detail)))
                          : "libultrahdr error " + std::to_string(error.error_code));
  return true;
}
#endif
} // unnamed namespace

JpegFacts ScanJpeg(const uint8_t* data, size_t size)
{
  JpegFacts facts;
  if (!data || size < 2 || data[0] != 0xFF || data[1] != 0xD8)
    return facts;
  facts.jpeg = true;
  size_t pos = 2;
  while (true)
  {
    if (pos >= size)
      return facts;
    if (data[pos] != 0xFF)
    {
      // not a marker where one must be: nothing more is read of it
      facts.complete = true;
      return facts;
    }
    while (pos < size && data[pos] == 0xFF)
      ++pos;
    if (pos >= size)
      return facts;
    const uint8_t code = data[pos++];
    if (code == 0xDA || code == 0xD9) // the first scan, or the end
    {
      facts.complete = true;
      return facts;
    }
    if (code == 0x01 || (code >= 0xD0 && code <= 0xD7)) // markers without a length
      continue;
    if (size - pos < 2)
      return facts;
    const size_t length = (static_cast<size_t>(data[pos]) << 8) | data[pos + 1];
    if (length < 2)
    {
      facts.complete = true;
      return facts;
    }
    if (size - pos < length)
      return facts;
    const uint8_t* p = data + pos + 2;
    const size_t n = length - 2;
    if (code == 0xE1)
    {
      if (const int orientation = ExifOrientation(p, n); orientation)
        facts.orientation = orientation;
      else if (StartsWith(p, n, XMP_ID, sizeof(XMP_ID)) && Contains(p, n, GAIN_MAP_NS))
        facts.gainMap = true;
    }
    else if (code == 0xE2 && StartsWith(p, n, ISO_ID, sizeof(ISO_ID)))
      facts.gainMap = true;
    pos += length;
  }
}

HDRSTILL::Signal SignalOf(const std::string& extension,
                          const JpegFacts& facts,
                          bool displayHdr10,
                          bool decoder)
{
  const bool jpegName = extension == ".jpg" || extension == ".jpeg";
  return jpegName && facts.jpeg && facts.gainMap && displayHdr10 && decoder
             ? HDRSTILL::Signal::PQ
             : HDRSTILL::Signal::NONE;
}

bool HasDecoder()
{
#if defined(HAVE_LIBULTRAHDR)
  return true;
#else
  return false;
#endif
}

AVFrame* DecodeToPq(const uint8_t* data, size_t size, double headroom, std::string& why, double* weight)
{
#if !defined(HAVE_LIBULTRAHDR)
  (void)data;
  (void)size;
  (void)headroom;
  (void)weight;
  why = "this Kodi was built without libultrahdr";
  return nullptr;
#else
  if (!data || size == 0)
  {
    why = "an empty file";
    return nullptr;
  }
  std::unique_ptr<uhdr_codec_private_t, void (*)(uhdr_codec_private_t*)> decoder(
      uhdr_create_decoder(), uhdr_release_decoder);
  if (!decoder)
  {
    why = "libultrahdr made no decoder";
    return nullptr;
  }
  uhdr_compressed_image_t in{};
  in.data = const_cast<uint8_t*>(data);
  in.data_sz = size;
  in.capacity = size;
  in.cg = UHDR_CG_UNSPECIFIED;
  in.ct = UHDR_CT_UNSPECIFIED;
  in.range = UHDR_CR_UNSPECIFIED;
  // (the output is set before the probe: after it the decoder takes no more settings; the display's boost only where
  // its headroom is known, else libultrahdr applies the whole map)
  const bool known = std::isfinite(headroom);
  const float boost = known ? static_cast<float>(std::exp2(std::clamp(headroom, 0.0, 100.0))) : 0.0f;
  if (Failed(uhdr_dec_set_image(decoder.get(), &in), "the file", why) ||
      Failed(uhdr_dec_set_out_img_format(decoder.get(), UHDR_IMG_FMT_64bppRGBAHalfFloat),
             "the format", why) ||
      Failed(uhdr_dec_set_out_color_transfer(decoder.get(), UHDR_CT_LINEAR), "the transfer", why) ||
      (known && Failed(uhdr_dec_set_out_max_display_boost(decoder.get(), boost), "the display's headroom", why)) ||
      Failed(uhdr_dec_probe(decoder.get()), "its gain map", why))
    return nullptr;
  if (weight)
  {
    const uhdr_gainmap_metadata_t* metadata = uhdr_dec_get_gainmap_metadata(decoder.get());
    *weight = !known     ? 1.0
              : metadata ? AppliedWeight(*metadata, boost)
                         : std::numeric_limits<double>::quiet_NaN();
  }
  const int64_t width = uhdr_dec_get_image_width(decoder.get());
  const int64_t height = uhdr_dec_get_image_height(decoder.get());
  if (width < 2 || height < 2 || width * height > MAX_PIXELS)
  {
    why = "a picture of " + std::to_string(width) + "x" + std::to_string(height) +
          " (decoded up to " + std::to_string(MAX_PIXELS) + " pixels)";
    return nullptr;
  }
  if (Failed(uhdr_decode(decoder.get()), "decoding", why))
    return nullptr;
  const uhdr_raw_image_t* raw = uhdr_get_decoded_image(decoder.get());
  if (!raw || raw->fmt != UHDR_IMG_FMT_64bppRGBAHalfFloat || raw->ct != UHDR_CT_LINEAR ||
      raw->w != width || raw->h != height || !raw->planes[UHDR_PLANE_PACKED] ||
      raw->stride[UHDR_PLANE_PACKED] < raw->w)
  {
    why = "libultrahdr gave no picture of linear light";
    return nullptr;
  }
  Primaries from;
  switch (raw->cg)
  {
    case UHDR_CG_BT_709:
      from = BT709;
      break;
    case UHDR_CG_DISPLAY_P3:
      from = DISPLAY_P3;
      break;
    case UHDR_CG_BT_2100:
      from = BT2020;
      break;
    default:
      why = "a gamut it does not name (" + std::to_string(raw->cg) + ")";
      return nullptr;
  }

  std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(),
                                                     [](AVFrame* f) { av_frame_free(&f); });
  if (!frame)
  {
    why = "no memory for the picture";
    return nullptr;
  }
  frame->format = AV_PIX_FMT_YUV444P16;
  frame->width = static_cast<int>(width);
  frame->height = static_cast<int>(height);
  frame->color_range = AVCOL_RANGE_MPEG;
  frame->color_primaries = AVCOL_PRI_BT2020;
  frame->color_trc = AVCOL_TRC_SMPTE2084;
  frame->colorspace = AVCOL_SPC_BT2020_NCL;
  if (av_frame_get_buffer(frame.get(), 0) < 0)
  {
    why = "no memory for the picture";
    return nullptr;
  }

  static const CHalfTable half;
  static const CPqTable pq;
  const Matrix m = ToBt2020(from);
  float mf[3][3];
  constexpr double scale = static_cast<double>(SDR_WHITE_NITS) / 10000.0;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      mf[i][j] = static_cast<float>(m[i][j] * scale);
  // BT.2020 non-constant luminance; limited range at 16 bits: Y' 4096 to 60160, Cb, Cr 4096 to 61440
  constexpr float KR = 0.2627f, KB = 0.0593f, KG = 1.0f - KR - KB;
  constexpr float CB = 1.0f / (2.0f * (1.0f - KB)), CR = 1.0f / (2.0f * (1.0f - KR));
  const auto code = [](float v) -> uint16_t
  { return static_cast<uint16_t>(std::clamp(std::lround(v), 0L, 65535L)); };
  float maxLight = 0;
  double sumLight = 0;
  for (int64_t y = 0; y < height; ++y)
  {
    const auto* src = static_cast<const uint16_t*>(raw->planes[UHDR_PLANE_PACKED]) +
                      static_cast<size_t>(y) * raw->stride[UHDR_PLANE_PACKED] * 4;
    auto* py = reinterpret_cast<uint16_t*>(frame->data[0] + y * frame->linesize[0]);
    auto* pb = reinterpret_cast<uint16_t*>(frame->data[1] + y * frame->linesize[1]);
    auto* pr = reinterpret_cast<uint16_t*>(frame->data[2] + y * frame->linesize[2]);
    float rowMax = 0;
    double rowSum = 0;
    for (int64_t x = 0; x < width; ++x, src += 4)
    {
      const float r = half(src[0]), g = half(src[1]), b = half(src[2]);
      float l[3];
      for (int i = 0; i < 3; ++i)
        l[i] = std::clamp(mf[i][0] * r + mf[i][1] * g + mf[i][2] * b, 0.0f, 1.0f);
      const float brightest = std::max({l[0], l[1], l[2]});
      rowMax = std::max(rowMax, brightest);
      rowSum += static_cast<double>(brightest);
      const float rp = pq(l[0]), gp = pq(l[1]), bp = pq(l[2]);
      const float yp = KR * rp + KG * gp + KB * bp;
      py[x] = code(4096.0f + 56064.0f * yp);
      pb[x] = code(32768.0f + 57344.0f * (bp - yp) * CB);
      pr[x] = code(32768.0f + 57344.0f * (rp - yp) * CR);
    }
    maxLight = std::max(maxLight, rowMax);
    sumLight += rowSum;
  }
  AVContentLightMetadata* cll = av_content_light_metadata_create_side_data(frame.get());
  if (!cll)
  {
    why = "no memory for the light levels";
    return nullptr;
  }
  cll->MaxCLL = static_cast<unsigned>(std::lround(maxLight * 10000.0f));
  cll->MaxFALL =
      static_cast<unsigned>(std::lround(sumLight / static_cast<double>(width * height) * 10000.0));
  return frame.release();
#endif
}
} // namespace KODI::PICTURES::HDRGAINMAP
