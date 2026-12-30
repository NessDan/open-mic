#include "openmic/ui_renderer.h"

#include <wincodec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "openmic/key_controller.h"

namespace openmic {
namespace {

struct Color {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
  uint8_t a = 255;
};

constexpr Color rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) { return {r, g, b, a}; }

constexpr COLORREF to_colorref(Color c) { return RGB(c.r, c.g, c.b); }

constexpr uint32_t pack_bgra(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
         (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

// Palette — flagship dark hardware aesthetic (no neon/SaaS bloat).
constexpr Color kCanvasBg = rgb(0x1A, 0x1A, 0x19);
constexpr Color kCardBg = rgb(0x12, 0x12, 0x11);
constexpr Color kControlBg = rgb(0x19, 0x19, 0x18);
constexpr Color kControlHoverBg = rgb(0x21, 0x21, 0x1F);
constexpr Color kRecessedBg = rgb(0x0B, 0x0B, 0x0A);
constexpr Color kBorderHairline = rgb(0x2E, 0x2E, 0x2E);
constexpr Color kBorderSubtle = rgb(0x24, 0x24, 0x22);
constexpr Color kBorderHover = rgb(0x48, 0x48, 0x44);

constexpr Color kInkPrimary = rgb(0xF5, 0xF5, 0xF3);
constexpr Color kInkSecondary = rgb(0x8E, 0x8E, 0x8A);
constexpr Color kInkDim = rgb(0x5E, 0x5E, 0x5A);

constexpr Color kAccentTx = rgb(0xFF, 0x5C, 0x00);     // Signal orange
constexpr Color kAccentLive = rgb(0x2E, 0xCC, 0x71);   // Crisp emerald
constexpr Color kAccentMuted = rgb(0xE5, 0x48, 0x4D);  // Crimson
constexpr Color kAccentAmber = rgb(0xF5, 0xA6, 0x23);  // Click/calibration amber
constexpr Color kTraceIdle = rgb(0x74, 0x74, 0x6F);    // Neutral phosphor trace
constexpr Color kTrackTrough = rgb(0x26, 0x26, 0x24);  // Slider track background
constexpr Color kTooltipBg = rgb(0x22, 0x22, 0x20);    // Elevated popover obsidian
constexpr Color kTooltipBorder = rgb(0x56, 0x56, 0x50);
constexpr Color kTooltipBodyInk = rgb(0xC8, 0xC8, 0xC2);

template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ~ComPtr() { reset(); }

  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;

  T** put() {
    reset();
    return &ptr_;
  }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

  void reset() {
    if (ptr_ != nullptr) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }

 private:
  T* ptr_ = nullptr;
};

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

inline Color lerp_color(Color a, Color b, float t) {
  t = clamp01(t);
  return {
      static_cast<uint8_t>(std::lround(a.r + (b.r - a.r) * t)),
      static_cast<uint8_t>(std::lround(a.g + (b.g - a.g) * t)),
      static_cast<uint8_t>(std::lround(a.b + (b.b - a.b) * t)),
      static_cast<uint8_t>(std::lround(a.a + (b.a - a.a) * t)),
  };
}

inline void blend_pixel_opaque_a256(uint32_t& dst, Color src, uint32_t a256) {
  if (a256 == 0u) return;
  if (a256 >= 256u) {
    dst = pack_bgra(src.r, src.g, src.b, 0xFF);
    return;
  }
  const uint32_t inv = 256u - a256;
  const uint32_t px = dst;
  const uint32_t dr = (px >> 16) & 0xFFu;
  const uint32_t dg = (px >> 8) & 0xFFu;
  const uint32_t db = px & 0xFFu;
  const uint32_t out_r = (static_cast<uint32_t>(src.r) * a256 + dr * inv + 128u) >> 8;
  const uint32_t out_g = (static_cast<uint32_t>(src.g) * a256 + dg * inv + 128u) >> 8;
  const uint32_t out_b = (static_cast<uint32_t>(src.b) * a256 + db * inv + 128u) >> 8;
  dst = 0xFF000000u | (out_r << 16) | (out_g << 8) | out_b;
}

inline void blend_pixel_opaque(uint32_t& dst, Color src, float coverage) {
  const uint32_t a256 = static_cast<uint32_t>(
      clamp01(coverage * (static_cast<float>(src.a) / 255.0f)) * 256.0f + 0.5f);
  blend_pixel_opaque_a256(dst, src, a256);
}

inline void blend_pixel_premul(uint32_t& dst, Color src, float src_alpha) {
  const float sa = clamp01(src_alpha);
  if (sa <= 0.0f) return;
  const float inv = 1.0f - sa;
  const float da = static_cast<float>((dst >> 24) & 0xFFu) / 255.0f;
  const float dr = static_cast<float>((dst >> 16) & 0xFFu);
  const float dg = static_cast<float>((dst >> 8) & 0xFFu);
  const float db = static_cast<float>(dst & 0xFFu);

  const float out_a = sa + da * inv;
  const float out_r = static_cast<float>(src.r) * sa + dr * inv;
  const float out_g = static_cast<float>(src.g) * sa + dg * inv;
  const float out_b = static_cast<float>(src.b) * sa + db * inv;

  const uint8_t a8 = static_cast<uint8_t>(std::clamp(out_a * 255.0f + 0.5f, 0.0f, 255.0f));
  const uint8_t r8 = static_cast<uint8_t>(std::clamp(out_r + 0.5f, 0.0f, static_cast<float>(a8)));
  const uint8_t g8 = static_cast<uint8_t>(std::clamp(out_g + 0.5f, 0.0f, static_cast<float>(a8)));
  const uint8_t b8 = static_cast<uint8_t>(std::clamp(out_b + 0.5f, 0.0f, static_cast<float>(a8)));
  dst = pack_bgra(r8, g8, b8, a8);
}

// Signed distance to axis-aligned rounded box centered at (cx, cy) with half-extents (hx, hy).
inline float sdf_rounded_box(float px, float py, float cx, float cy, float hx, float hy, float r) {
  const float qx = std::fabs(px - cx) - (hx - r);
  const float qy = std::fabs(py - cy) - (hy - r);
  const float ox = std::max(qx, 0.0f);
  const float oy = std::max(qy, 0.0f);
  const float outside = std::sqrt(ox * ox + oy * oy);
  const float inside = std::min(std::max(qx, qy), 0.0f);
  return outside + inside - r;
}

void fill_solid_opaque(DibSurface& s, Color c) {
  const uint32_t px = pack_bgra(c.r, c.g, c.b, 0xFF);
  const size_t total = static_cast<size_t>(s.width) * static_cast<size_t>(s.height);
  std::fill(s.pixels, s.pixels + total, px);
}

void draw_rect_solid(DibSurface& s, float x, float y, float w, float h, Color c) {
  const int x0 = std::max(0, static_cast<int>(std::floor(x)));
  const int y0 = std::max(0, static_cast<int>(std::floor(y)));
  const int x1 = std::min(s.width, static_cast<int>(std::ceil(x + w)));
  const int y1 = std::min(s.height, static_cast<int>(std::ceil(y + h)));
  if (x0 >= x1 || y0 >= y1) return;
  for (int py = y0; py < y1; ++py) {
    uint32_t* row = s.pixels + static_cast<size_t>(py) * static_cast<size_t>(s.width);
    for (int px = x0; px < x1; ++px) {
      blend_pixel_opaque(row[px], c, 1.0f);
    }
  }
}

void draw_rounded_rect(DibSurface& s, RectF rect, float radius, Color fill, Color border,
                       float border_w = 1.0f) {
  if (rect.w <= 0.0f || rect.h <= 0.0f) return;
  const float r = std::min({radius, rect.w * 0.5f, rect.h * 0.5f});
  const float cx = rect.x + rect.w * 0.5f;
  const float cy = rect.y + rect.h * 0.5f;
  const float hx = rect.w * 0.5f;
  const float hy = rect.h * 0.5f;

  const int x0 = std::max(0, static_cast<int>(std::floor(rect.x - 1.5f)));
  const int y0 = std::max(0, static_cast<int>(std::floor(rect.y - 1.5f)));
  const int x1 = std::min(s.width, static_cast<int>(std::ceil(rect.x + rect.w + 1.5f)));
  const int y1 = std::min(s.height, static_cast<int>(std::ceil(rect.y + rect.h + 1.5f)));
  if (x0 >= x1 || y0 >= y1) return;

  const bool has_border = border.a > 0 && border_w > 0.0f;
  const float effective_bw = has_border ? border_w : 0.0f;
  const uint32_t packed_fill = pack_bgra(fill.r, fill.g, fill.b, 0xFF);

  auto shade_from_dist = [&](uint32_t& dst, float d) {
    if (d > 1.0f) return;
    const float outer_cov = clamp01(0.5f - d);
    if (outer_cov <= 0.0f) return;
    if (!has_border) {
      if (fill.a > 0) {
        blend_pixel_opaque(dst, fill, outer_cov);
      }
    } else {
      const float inner_cov = clamp01(0.5f - (d + border_w));
      if (inner_cov >= 0.999f) {
        if (fill.a == 255) {
          dst = packed_fill;
        } else if (fill.a > 0) {
          blend_pixel_opaque(dst, fill, 1.0f);
        }
      } else {
        if (fill.a > 0 && inner_cov > 0.0f) {
          blend_pixel_opaque(dst, fill, inner_cov);
        }
        const float border_cov = clamp01(outer_cov - inner_cov);
        if (border_cov > 0.0f) {
          blend_pixel_opaque(dst, border, border_cov);
        }
      }
    }
  };

  // Horizontal bounds separating left/right corner/border zones from flat center span.
  const float corner_pad_x = std::max(r, effective_bw) + 1.5f;
  const float corner_pad_y = std::max(r, effective_bw) + 1.5f;
  const int mid_x0 = std::clamp(static_cast<int>(std::ceil(rect.x + corner_pad_x)), x0, x1);
  const int mid_x1 =
      std::clamp(static_cast<int>(std::floor(rect.x + rect.w - corner_pad_x)), mid_x0, x1);
  const int mid_y0 = std::clamp(static_cast<int>(std::ceil(rect.y + corner_pad_y)), y0, y1);
  const int mid_y1 =
      std::clamp(static_cast<int>(std::floor(rect.y + rect.h - corner_pad_y)), mid_y0, y1);

  for (int py = y0; py < y1; ++py) {
    uint32_t* row = s.pixels + static_cast<size_t>(py) * static_cast<size_t>(s.width);
    const float fy = static_cast<float>(py) + 0.5f;

    if (py >= mid_y0 && py < mid_y1) {
      // Middle band: qy < 0 everywhere, so d = |fx - cx| - hx (zero sqrt!).
      for (int px = x0; px < mid_x0; ++px) {
        const float fx = static_cast<float>(px) + 0.5f;
        shade_from_dist(row[px], std::fabs(fx - cx) - hx);
      }
      if (mid_x0 < mid_x1 && fill.a > 0) {
        if (fill.a == 255) {
          std::fill(row + mid_x0, row + mid_x1, packed_fill);
        } else {
          for (int px = mid_x0; px < mid_x1; ++px) {
            blend_pixel_opaque(row[px], fill, 1.0f);
          }
        }
      }
      for (int px = mid_x1; px < x1; ++px) {
        const float fx = static_cast<float>(px) + 0.5f;
        shade_from_dist(row[px], std::fabs(fx - cx) - hx);
      }
    } else {
      // Top/bottom bands: SDF with sqrt ONLY in the tiny left/right corner squares;
      // the straight center strip between corners has constant d = |fy - cy| - hy!
      for (int px = x0; px < mid_x0; ++px) {
        const float fx = static_cast<float>(px) + 0.5f;
        shade_from_dist(row[px], sdf_rounded_box(fx, fy, cx, cy, hx, hy, r));
      }
      if (mid_x0 < mid_x1) {
        const float d_row = std::fabs(fy - cy) - hy;
        if (d_row <= 1.0f) {
          const float outer_cov = clamp01(0.5f - d_row);
          if (outer_cov > 0.0f) {
            if (!has_border) {
              if (fill.a == 255 && outer_cov >= 0.999f) {
                std::fill(row + mid_x0, row + mid_x1, packed_fill);
              } else if (fill.a > 0) {
                for (int px = mid_x0; px < mid_x1; ++px) {
                  blend_pixel_opaque(row[px], fill, outer_cov);
                }
              }
            } else {
              const float inner_cov = clamp01(0.5f - (d_row + border_w));
              if (inner_cov >= 0.999f) {
                if (fill.a == 255) {
                  std::fill(row + mid_x0, row + mid_x1, packed_fill);
                } else if (fill.a > 0) {
                  for (int px = mid_x0; px < mid_x1; ++px) {
                    blend_pixel_opaque(row[px], fill, 1.0f);
                  }
                }
              } else {
                const float border_cov = clamp01(outer_cov - inner_cov);
                if (inner_cov <= 0.0f && border.a == 255 && border_cov >= 0.999f) {
                  std::fill(row + mid_x0, row + mid_x1,
                            pack_bgra(border.r, border.g, border.b, 0xFF));
                } else {
                  for (int px = mid_x0; px < mid_x1; ++px) {
                    if (fill.a > 0 && inner_cov > 0.0f) {
                      blend_pixel_opaque(row[px], fill, inner_cov);
                    }
                    if (border_cov > 0.0f) {
                      blend_pixel_opaque(row[px], border, border_cov);
                    }
                  }
                }
              }
            }
          }
        }
      }
      for (int px = mid_x1; px < x1; ++px) {
        const float fx = static_cast<float>(px) + 0.5f;
        shade_from_dist(row[px], sdf_rounded_box(fx, fy, cx, cy, hx, hy, r));
      }
    }
  }
}

void draw_circle_aa(DibSurface& s, float cx, float cy, float radius, Color fill) {
  const int x0 = std::max(0, static_cast<int>(std::floor(cx - radius - 1.5f)));
  const int y0 = std::max(0, static_cast<int>(std::floor(cy - radius - 1.5f)));
  const int x1 = std::min(s.width, static_cast<int>(std::ceil(cx + radius + 1.5f)));
  const int y1 = std::min(s.height, static_cast<int>(std::ceil(cy + radius + 1.5f)));
  for (int py = y0; py < y1; ++py) {
    uint32_t* row = s.pixels + static_cast<size_t>(py) * static_cast<size_t>(s.width);
    const float dy = static_cast<float>(py) + 0.5f - cy;
    for (int px = x0; px < x1; ++px) {
      const float dx = static_cast<float>(px) + 0.5f - cx;
      const float d = std::sqrt(dx * dx + dy * dy) - radius;
      if (d < 1.0f) {
        blend_pixel_opaque(row[px], fill, clamp01(0.5f - d));
      }
    }
  }
}

void draw_led_dot(DibSurface& s, float cx, float cy, float radius, Color color, bool glowing) {
  if (glowing) {
    const float glow_r = radius * 2.4f;
    const int x0 = std::max(0, static_cast<int>(std::floor(cx - glow_r - 1.0f)));
    const int y0 = std::max(0, static_cast<int>(std::floor(cy - glow_r - 1.0f)));
    const int x1 = std::min(s.width, static_cast<int>(std::ceil(cx + glow_r + 1.0f)));
    const int y1 = std::min(s.height, static_cast<int>(std::ceil(cy + glow_r + 1.0f)));
    for (int py = y0; py < y1; ++py) {
      uint32_t* row = s.pixels + static_cast<size_t>(py) * static_cast<size_t>(s.width);
      const float dy = static_cast<float>(py) + 0.5f - cy;
      for (int px = x0; px < x1; ++px) {
        const float dx = static_cast<float>(px) + 0.5f - cx;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist < glow_r) {
          const float t = 1.0f - (dist / glow_r);
          blend_pixel_opaque(row[px], color, t * t * 0.34f);
        }
      }
    }
  }
  draw_circle_aa(s, cx, cy, radius, color);
}

void draw_hline(DibSurface& s, float x0, float x1, float y, Color c, bool dashed = false,
                float dash_len = 5.0f, float gap_len = 4.0f) {
  const int py = static_cast<int>(std::lround(y));
  if (py < 0 || py >= s.height) return;
  const int ix0 = std::max(0, static_cast<int>(std::floor(x0)));
  const int ix1 = std::min(s.width, static_cast<int>(std::ceil(x1)));
  if (ix0 >= ix1) return;
  uint32_t* row = s.pixels + static_cast<size_t>(py) * static_cast<size_t>(s.width);
  const float period = dash_len + gap_len;
  for (int px = ix0; px < ix1; ++px) {
    if (dashed && period > 0.0f) {
      const float phase = std::fmod(static_cast<float>(px - ix0), period);
      if (phase >= dash_len) continue;
    }
    blend_pixel_opaque(row[px], c, 1.0f);
  }
}

void draw_vline(DibSurface& s, float x, float y0, float y1, Color c) {
  const int px = static_cast<int>(std::lround(x));
  if (px < 0 || px >= s.width) return;
  const int iy0 = std::max(0, static_cast<int>(std::floor(y0)));
  const int iy1 = std::min(s.height, static_cast<int>(std::ceil(y1)));
  for (int py = iy0; py < iy1; ++py) {
    blend_pixel_opaque(s.pixels[static_cast<size_t>(py) * static_cast<size_t>(s.width) + px], c,
                       1.0f);
  }
}

void draw_segment_aa(DibSurface& s, float x0, float y0, float x1, float y1, float half_thick,
                     Color c, RectF clip) {
  const float pad = half_thick + 1.5f;
  const int min_x = std::max(static_cast<int>(std::floor(clip.x)),
                             static_cast<int>(std::floor(std::min(x0, x1) - pad)));
  const int max_x = std::min(static_cast<int>(std::ceil(clip.x + clip.w)),
                             static_cast<int>(std::ceil(std::max(x0, x1) + pad)));
  const int min_y = std::max(static_cast<int>(std::floor(clip.y)),
                             static_cast<int>(std::floor(std::min(y0, y1) - pad)));
  const int max_y = std::min(static_cast<int>(std::ceil(clip.y + clip.h)),
                             static_cast<int>(std::ceil(std::max(y0, y1) + pad)));
  const int cx0 = std::max(0, min_x);
  const int cx1 = std::min(s.width, max_x);
  const int cy0 = std::max(0, min_y);
  const int cy1 = std::min(s.height, max_y);
  if (cx0 >= cx1 || cy0 >= cy1) return;

  const float dx = x1 - x0;
  const float dy = y1 - y0;
  const float len2 = dx * dx + dy * dy;
  const float inv_len2 = (len2 > 1e-6f) ? (1.0f / len2) : 0.0f;
  const float max_r = half_thick + 1.0f;
  const float max_r2 = max_r * max_r;

  for (int py = cy0; py < cy1; ++py) {
    uint32_t* row = s.pixels + static_cast<size_t>(py) * static_cast<size_t>(s.width);
    const float fy = static_cast<float>(py) + 0.5f;
    const float py_off = fy - y0;
    for (int px = cx0; px < cx1; ++px) {
      const float fx = static_cast<float>(px) + 0.5f;
      const float t = (inv_len2 > 0.0f) ? clamp01(((fx - x0) * dx + py_off * dy) * inv_len2) : 0.0f;
      const float ddx = fx - (x0 + dx * t);
      const float ddy = fy - (y0 + dy * t);
      const float dist2 = ddx * ddx + ddy * ddy;
      if (dist2 < max_r2) {
        const float dist = std::sqrt(dist2) - half_thick;
        blend_pixel_opaque(row[px], c, clamp01(0.5f - dist));
      }
    }
  }
}

std::wstring safe_utf8_to_wide(std::string_view utf8) {
  if (utf8.empty()) return {};
  std::wstring from_cfg = utf8_to_wide(utf8);
  if (!from_cfg.empty()) return from_cfg;
  const int needed =
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) return {};
  std::wstring out(static_cast<size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  return out;
}

std::wstring format_vk_label(uint32_t vk) {
  if (vk == 0) return L"NONE";
  std::string name = vk_to_display_name(vk);
  if (!name.empty() && name != "None") {
    std::wstring w = safe_utf8_to_wide(name);
    for (wchar_t& ch : w) {
      if (ch >= L'a' && ch <= L'z') ch = static_cast<wchar_t>(ch - L'a' + L'A');
    }
    return w;
  }
  // Fallback when config.cpp vk mapping is unavailable or unmapped.
  if (vk >= VK_F1 && vk <= VK_F24) {
    return L"F" + std::to_wstring(vk - VK_F1 + 1);
  }
  if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
    return std::wstring(1, static_cast<wchar_t>(vk));
  }
  switch (vk) {
    case VK_XBUTTON1:
      return L"MOUSE4";
    case VK_XBUTTON2:
      return L"MOUSE5";
    case VK_MBUTTON:
      return L"MOUSE3";
    case VK_CAPITAL:
      return L"CAPS";
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_SHIFT:
      return L"SHIFT";
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_CONTROL:
      return L"CTRL";
    case VK_LMENU:
    case VK_RMENU:
    case VK_MENU:
      return L"ALT";
    case VK_SPACE:
      return L"SPACE";
    case VK_OEM_3:
      return L"`";
    default: {
      wchar_t buf[16]{};
      std::swprintf(buf, 16, L"VK_%02X", vk);
      return buf;
    }
  }
}

std::wstring format_db(float db, int decimals = 1) {
  const float clamped = std::clamp(db, -96.0f, 0.0f);
  wchar_t buf[32]{};
  if (decimals == 0) {
    std::swprintf(buf, 32, L"%.0f dB", clamped);
  } else {
    std::swprintf(buf, 32, L"%.1f dB", clamped);
  }
  return buf;
}

std::wstring format_channel_mode(ChannelMode mode) {
  switch (mode) {
    case ChannelMode::AutoMax:
      return L"AUTO / MAX";
    case ChannelMode::LeftCh1:
      return L"LEFT CH1 (XLR)";
    case ChannelMode::RightCh2:
      return L"RIGHT CH2";
  }
  return L"AUTO / MAX";
}

std::wstring format_hud_mode(HudMode mode) {
  switch (mode) {
    case HudMode::Off:
      return L"HUD: OFF";
    case HudMode::MutedOnly:
      return L"HUD: MUTED ONLY";
    case HudMode::Always:
      return L"HUD: ALWAYS";
  }
  return L"HUD: MUTED ONLY";
}

std::wstring format_hud_corner(HudCorner corner) {
  switch (corner) {
    case HudCorner::TopLeft:
      return L"POS: TOP-LEFT";
    case HudCorner::TopRight:
      return L"POS: TOP-RIGHT";
    case HudCorner::BottomLeft:
      return L"POS: BOT-LEFT";
    case HudCorner::BottomRight:
      return L"POS: BOT-RIGHT";
  }
  return L"POS: TOP-RIGHT";
}

HFONT create_font(const wchar_t* face, float px_height, int weight, DWORD quality) {
  LOGFONTW lf{};
  lf.lfHeight = -static_cast<LONG>(std::max(8L, std::lround(px_height)));
  lf.lfWeight = weight;
  lf.lfCharSet = DEFAULT_CHARSET;
  lf.lfOutPrecision = OUT_TT_PRECIS;
  lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
  lf.lfQuality = static_cast<BYTE>(quality);
  lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
  wcsncpy_s(lf.lfFaceName, LF_FACESIZE, face, _TRUNCATE);
  return CreateFontIndirectW(&lf);
}

struct FontSlot {
  HFONT handle = nullptr;
  int cap_dy = 0;
};

void fix_alpha_rect(DibSurface& s, const RECT& r) {
  const int x0 = std::max(0, static_cast<int>(r.left) - 1);
  const int y0 = std::max(0, static_cast<int>(r.top) - 1);
  const int x1 = std::min(s.width, static_cast<int>(r.right) + 1);
  const int y1 = std::min(s.height, static_cast<int>(r.bottom) + 1);
  if (x0 >= x1 || y0 >= y1) return;
  const size_t stride = static_cast<size_t>(s.width);
  for (int py = y0; py < y1; ++py) {
    uint32_t* row = s.pixels + static_cast<size_t>(py) * stride;
    for (int px = x0; px < x1; ++px) {
      row[px] |= 0xFF000000u;
    }
  }
}

int measure_font_cap_dy(DibSurface& probe, HFONT font, float px_height) {
  if (font == nullptr) return 0;
  int probe_sz = std::max(48, static_cast<int>(std::ceil(px_height * 2.0f)));
  if ((probe_sz & 1) != 0) ++probe_sz;
  if (!probe.create(probe_sz, probe_sz)) return 0;
  std::memset(probe.pixels, 0,
              static_cast<size_t>(probe_sz) * static_cast<size_t>(probe_sz) * sizeof(uint32_t));

  HGDIOBJ prev = SelectObject(probe.dc, font);
  SetBkMode(probe.dc, TRANSPARENT);
  SetTextColor(probe.dc, RGB(0xFF, 0xFF, 0xFF));
  RECT r{0, 0, probe_sz, probe_sz};
  DrawTextW(probe.dc, L"H8", 2, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(probe.dc, prev);

  int ink_min_y = probe_sz;
  int ink_max_y = -1;
  for (int py = 0; py < probe_sz; ++py) {
    const uint32_t* row = probe.pixels + static_cast<size_t>(py) * static_cast<size_t>(probe_sz);
    for (int px = 0; px < probe_sz; ++px) {
      if ((row[px] & 0x00FFFFFFu) != 0u) {
        ink_min_y = std::min(ink_min_y, py);
        ink_max_y = std::max(ink_max_y, py);
        break;
      }
    }
  }
  if (ink_max_y < ink_min_y) return 0;
  const float box_center = 0.5f * static_cast<float>(probe_sz - 1);
  const float ink_center = 0.5f * static_cast<float>(ink_min_y + ink_max_y);
  return std::clamp(static_cast<int>(std::lround(box_center - ink_center)), -6, 6);
}

void draw_text_gdi(HDC dc, const FontSlot& font, Color color, RectF rect, const std::wstring& text,
                   UINT flags, DibSurface* alpha_fix_surface = nullptr) {
  if (text.empty() || font.handle == nullptr) return;
  HGDIOBJ prev = SelectObject(dc, font.handle);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, to_colorref(color));
  RECT r{
      static_cast<LONG>(std::lround(rect.x)),
      static_cast<LONG>(std::lround(rect.y)),
      static_cast<LONG>(std::lround(rect.x + rect.w)),
      static_cast<LONG>(std::lround(rect.y + rect.h)),
  };
  if ((flags & DT_VCENTER) != 0u) {
    r.top += font.cap_dy;
    r.bottom += font.cap_dy;
  }
  DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &r,
            flags | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(dc, prev);
  if (alpha_fix_surface != nullptr && alpha_fix_surface->valid()) {
    fix_alpha_rect(*alpha_fix_surface, r);
  }
}

}  // namespace

// ============================================================================
// DibSurface
// ============================================================================

bool DibSurface::create(int w, int h) {
  if (w <= 0 || h <= 0) {
    destroy();
    return false;
  }
  if (valid() && width == w && height == h) {
    return true;
  }

  destroy();

  dc = CreateCompatibleDC(nullptr);
  if (dc == nullptr) {
    return false;
  }

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;  // Top-down 32-bit BGRA
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  bitmap = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bitmap == nullptr || bits == nullptr) {
    destroy();
    return false;
  }

  old_bitmap = SelectObject(dc, bitmap);
  pixels = static_cast<uint32_t*>(bits);
  width = w;
  height = h;
  std::memset(pixels, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * sizeof(uint32_t));
  return true;
}

void DibSurface::destroy() {
  if (dc != nullptr && old_bitmap != nullptr) {
    SelectObject(dc, old_bitmap);
    old_bitmap = nullptr;
  }
  if (bitmap != nullptr) {
    DeleteObject(bitmap);
    bitmap = nullptr;
  }
  if (dc != nullptr) {
    DeleteDC(dc);
    dc = nullptr;
  }
  pixels = nullptr;
  width = 0;
  height = 0;
}

// ============================================================================
// UiRenderer::Impl
// ============================================================================

struct UiRenderer::Impl {
  float cached_dpi = 0.0f;

  FontSlot f_wordmark{};
  FontSlot f_section{};
  FontSlot f_label_bold{};
  FontSlot f_label{};
  FontSlot f_micro{};
  FontSlot f_mono_bold{};
  FontSlot f_mono{};
  FontSlot f_mono_small{};
  FontSlot f_mono_tiny{};
  HFONT f_hud_aa = nullptr;

  struct StaticChromeKey {
    AppConfig config{};
    bool transmitting = false;
    bool muted = false;
    bool cough_muted = false;
    bool chat_paused = false;
    bool calibrating = false;
    int cal_progress_milli = 0;
    bool click_rejected = false;
    bool device_connected = false;
    bool focused_fullscreen = false;
    int bind_countdown_sec = 0;
    int add_game_countdown_sec = 0;
    std::wstring active_device_name;
    std::wstring focused_exe_name;
    ControlId hovered_control = ControlId::None;
    ControlId active_drag_control = ControlId::None;
    bool capturing_ptt_key = false;
    bool capturing_mute_key = false;
    std::wstring status_toast;
    int dpi_milli = 0;
    int width = 0;
    int height = 0;

    bool operator==(const StaticChromeKey&) const = default;
  };

  DibSurface hud_scratch;
  DibSurface tooltip_text_scratch;
  DibSurface tooltip_card_scratch;
  TooltipTarget cached_tip_target = TooltipTarget::None;
  int cached_tip_dpi_milli = 0;
  int cached_tip_card_w = 0;
  int cached_tip_card_h = 0;

  DibSurface static_chrome;
  StaticChromeKey cached_chrome_key{};
  bool has_cached_chrome = false;
  std::vector<UiHitRegion> cached_hit_regions;
  std::vector<UiTooltipRegion> cached_tooltip_regions;
  HBITMAP last_surface_bitmap = nullptr;
  const uint32_t* last_surface_pixels = nullptr;
  int last_surface_w = 0;
  int last_surface_h = 0;
  bool last_surface_had_tooltip = false;

  ~Impl() { release_fonts(); }

  void release_fonts() {
    auto kill_slot = [](FontSlot& f) {
      if (f.handle != nullptr) {
        DeleteObject(f.handle);
        f.handle = nullptr;
      }
      f.cap_dy = 0;
    };
    kill_slot(f_wordmark);
    kill_slot(f_section);
    kill_slot(f_label_bold);
    kill_slot(f_label);
    kill_slot(f_micro);
    kill_slot(f_mono_bold);
    kill_slot(f_mono);
    kill_slot(f_mono_small);
    kill_slot(f_mono_tiny);
    if (f_hud_aa != nullptr) {
      DeleteObject(f_hud_aa);
      f_hud_aa = nullptr;
    }
    cached_dpi = 0.0f;
    cached_tip_target = TooltipTarget::None;
    cached_tip_dpi_milli = 0;
    cached_tip_card_w = 0;
    cached_tip_card_h = 0;
  }

  void ensure_fonts(float dpi) {
    const float clamped = std::clamp(dpi, 0.75f, 4.0f);
    if (std::fabs(clamped - cached_dpi) < 0.01f && f_wordmark.handle != nullptr) {
      return;
    }
    release_fonts();
    cached_dpi = clamped;

    const wchar_t* ui_face = L"Bahnschrift";
    const wchar_t* mono_face = L"Consolas";

    DibSurface cap_probe;
    auto make_slot = [&](const wchar_t* face, float px_h, int weight, DWORD quality) -> FontSlot {
      FontSlot slot{};
      slot.handle = create_font(face, px_h, weight, quality);
      slot.cap_dy = measure_font_cap_dy(cap_probe, slot.handle, px_h);
      return slot;
    };

    f_section = make_slot(ui_face, 11.5f * clamped, FW_BOLD, CLEARTYPE_QUALITY);
    f_label_bold = make_slot(ui_face, 13.0f * clamped, FW_SEMIBOLD, CLEARTYPE_QUALITY);
    f_label = make_slot(ui_face, 12.5f * clamped, FW_NORMAL, CLEARTYPE_QUALITY);
    f_micro = make_slot(ui_face, 10.5f * clamped, FW_SEMIBOLD, CLEARTYPE_QUALITY);

    f_mono_bold = make_slot(mono_face, 12.5f * clamped, FW_BOLD, CLEARTYPE_QUALITY);
    f_mono = make_slot(mono_face, 12.0f * clamped, FW_NORMAL, CLEARTYPE_QUALITY);
    f_mono_small = make_slot(mono_face, 10.5f * clamped, FW_NORMAL, CLEARTYPE_QUALITY);
    f_mono_tiny = make_slot(mono_face, 9.5f * clamped, FW_NORMAL, CLEARTYPE_QUALITY);
    f_wordmark = make_slot(ui_face, 23.0f * clamped, FW_BOLD, CLEARTYPE_QUALITY);

    // Grayscale anti-aliased (non-ClearType) font for clean alpha coverage extraction on HUD pill.
    f_hud_aa = create_font(ui_face, 13.5f * clamped, FW_BOLD, ANTIALIASED_QUALITY);
  }
};

UiRenderer::UiRenderer() : impl_(std::make_unique<Impl>()) {}

UiRenderer::~UiRenderer() = default;

void UiRenderer::release_caches() {
  if (!impl_) return;
  impl_->hud_scratch.destroy();
  impl_->tooltip_text_scratch.destroy();
  impl_->tooltip_card_scratch.destroy();
  impl_->cached_tip_target = TooltipTarget::None;
  impl_->cached_tip_dpi_milli = 0;
  impl_->cached_tip_card_w = 0;
  impl_->cached_tip_card_h = 0;
  impl_->static_chrome.destroy();
  impl_->has_cached_chrome = false;
  impl_->cached_hit_regions.clear();
  impl_->cached_tooltip_regions.clear();
  impl_->last_surface_bitmap = nullptr;
  impl_->last_surface_pixels = nullptr;
  impl_->last_surface_w = 0;
  impl_->last_surface_h = 0;
  impl_->last_surface_had_tooltip = false;
  impl_->release_fonts();
}

TooltipTarget UiRenderer::control_to_tooltip(ControlId id) {
  switch (id) {
    case ControlId::None:
      return TooltipTarget::None;
    case ControlId::MuteToggleBtn:
      return TooltipTarget::MuteToggleBtn;
    case ControlId::AutoCalibrateBtn:
      return TooltipTarget::AutoCalibrateBtn;
    case ControlId::OpenThresholdSlider:
      return TooltipTarget::OpenThresholdSlider;
    case ControlId::CloseThresholdSlider:
      return TooltipTarget::CloseThresholdSlider;
    case ControlId::VadModeToggle:
      return TooltipTarget::VadModeToggle;
    case ControlId::HoldMsSlider:
      return TooltipTarget::HoldMsSlider;
    case ControlId::ClickFilterSlider:
      return TooltipTarget::ClickFilterSlider;
    case ControlId::DeviceCycleBtn:
      return TooltipTarget::DeviceCycleBtn;
    case ControlId::ChannelCycleBtn:
      return TooltipTarget::ChannelCycleBtn;
    case ControlId::PttKeyBindBtn:
      return TooltipTarget::PttKeyBindBtn;
    case ControlId::PttF13Btn:
      return TooltipTarget::PttF13Btn;
    case ControlId::BindInGameBtn:
      return TooltipTarget::BindInGameBtn;
    case ControlId::MuteKeyBindBtn:
      return TooltipTarget::MuteKeyBindBtn;
    case ControlId::SameAsPttBtn:
      return TooltipTarget::SameAsPttBtn;
    case ControlId::SwallowKeyToggle:
      return TooltipTarget::SwallowKeyToggle;
    case ControlId::ChatGuardToggle:
      return TooltipTarget::ChatGuardToggle;
    case ControlId::FocusScopeToggle:
      return TooltipTarget::FocusScopeToggle;
    case ControlId::AddFocusedGameBtn:
      return TooltipTarget::AddFocusedGameBtn;
    case ControlId::CueVolumeSlider:
      return TooltipTarget::CueVolumeSlider;
    case ControlId::TestSoundBtn:
      return TooltipTarget::TestSoundBtn;
    case ControlId::PttClickCueToggle:
      return TooltipTarget::PttClickCueToggle;
    case ControlId::HudModeCycleBtn:
      return TooltipTarget::HudModeCycleBtn;
    case ControlId::HudCornerCycleBtn:
      return TooltipTarget::HudCornerCycleBtn;
    case ControlId::CloseToTrayToggle:
      return TooltipTarget::CloseToTrayToggle;
    case ControlId::StartupToggle:
      return TooltipTarget::StartupToggle;
  }
  return TooltipTarget::None;
}

TooltipCopy UiRenderer::tooltip_copy_for(TooltipTarget target) {
  switch (target) {
    case TooltipTarget::MuteToggleBtn:
      return {L"TOGGLE MICROPHONE MUTE",
              L"Cuts or restores voice transmission immediately and plays an audio cue. Same as "
              L"tapping your physical Mute key."};
    case TooltipTarget::AutoCalibrateBtn:
      return {L"AUTO-CALIBRATE (3 SECONDS)",
              L"Stay quiet for 3 seconds while OpenMic measures your room's noise floor and sets "
              L"optimal Open and Close thresholds."};
    case TooltipTarget::OpenThresholdSlider:
      return {L"OPEN THRESHOLD",
              L"Volume level (dBFS) your voice must reach to trigger Push-to-Talk. Scroll wheel "
              L"fine-tunes (\u00B10.5 dB); right-click resets to -36.0 dB."};
    case TooltipTarget::CloseThresholdSlider:
      return {L"CLOSE THRESHOLD (HYSTERESIS)",
              L"Lower level where your mic stays open once speaking so word endings don't cut out. "
              L"Scroll wheel fine-tunes (\u00B10.5 dB); right-click resets to -42.0 dB."};
    case TooltipTarget::VadModeToggle:
      return {L"VOICE DETECTION ENGINE",
              L"Smart Voice VAD rejects sharp mechanical keyboard clicks and mouse slams. Raw dB "
              L"Gate triggers purely on volume."};
    case TooltipTarget::HoldMsSlider:
      return {L"RELEASE HOLD TAIL",
              L"How long Push-to-Talk stays held after your voice drops below Close threshold. "
              L"Scroll wheel fine-tunes (\u00B110 ms); right-click resets to 280 ms."};
    case TooltipTarget::ClickFilterSlider:
      return {L"TRANSIENT CLICK FILTER",
              L"Minimum sustained voice duration before opening the mic in Smart Voice mode. "
              L"Scroll wheel fine-tunes (\u00B11 ms); right-click resets to 15 ms."};
    case TooltipTarget::DeviceCycleBtn:
      return {L"INPUT MICROPHONE",
              L"Click to cycle through active Windows recording devices and System Default. "
              L"Automatically reconnects if USB unplugs."};
    case TooltipTarget::ChannelCycleBtn:
      return {L"AUDIO INPUT CHANNEL",
              L"Selects which mic channel to monitor. Use Left Ch1 (XLR) or Auto/Max for "
              L"2-channel interfaces like Focusrite Scarlett."};
    case TooltipTarget::PttKeyBindBtn:
      return {L"IN-GAME PUSH-TO-TALK KEY",
              L"The key OpenMic automatically holds down while you speak. Match this to the "
              L"Push-to-Talk key bound in your game."};
    case TooltipTarget::PttF13Btn:
      return {L"USE F13 GHOST KEY",
              L"Sets PTT to F13 \u2014 a real Windows key not on physical keyboards, so talking "
              L"never types stray letters in game chat."};
    case TooltipTarget::BindInGameBtn:
      return {L"SEND PTT KEY TO GAME (3s)",
              L"Counts down 3 seconds, then taps your PTT key once so you can bind virtual keys "
              L"like F13 inside your game's settings."};
    case TooltipTarget::MuteKeyBindBtn:
      return {L"PHYSICAL MUTE TOGGLE KEY",
              L"Tap this physical keyboard or mouse button anytime to mute or unmute OpenMic with "
              L"a confirmation chime."};
    case TooltipTarget::SameAsPttBtn:
      return {L"SHARE PTT & MUTE KEY",
              L"Sets your physical Mute key to match your PTT key. OpenMic intercepts your "
              L"physical tap to mute while still sending auto-PTT."};
    case TooltipTarget::SwallowKeyToggle:
      return {L"SWALLOW MUTE KEYPRESS",
              L"Blocks your physical Mute key tap from reaching the game so muting won't trigger "
              L"abilities. Still types normally when alt-tabbed."};
    case TooltipTarget::ChatGuardToggle:
      return {L"IN-GAME CHAT GUARD",
              L"If PTT is a letter or number key, pressing Enter in-game pauses auto-PTT until "
              L"Enter or Esc so talking doesn't spam text chat."};
    case TooltipTarget::FocusScopeToggle:
      return {L"ACTIVATION FOCUS SCOPE",
              L"Fullscreen auto-detects games (plus Target Games) and sleeps your mic on the "
              L"desktop. Target Games uses only your .exe list; Global keeps the mic always on."};
    case TooltipTarget::AddFocusedGameBtn:
      return {L"+ ADD FOCUSED GAME (3s)",
              L"Click, then alt-tab into your game within 3 seconds to add its .exe to Target "
              L"Games. Right-click removes the last added game or resets defaults."};
    case TooltipTarget::CueVolumeSlider:
      return {L"AUDIO CUE VOLUME",
              L"Adjusts loudness of the Mute and Unmute confirmation chimes (0% mutes cues). "
              L"Scroll wheel fine-tunes (\u00B15%); right-click resets to 75%."};
    case TooltipTarget::TestSoundBtn:
      return {L"PREVIEW AUDIO CUE",
              L"Plays the synthesized chime at your current Cue Volume so you can check loudness "
              L"without toggling mute."};
    case TooltipTarget::PttClickCueToggle:
      return {L"PTT OPEN/CLOSE MICRO-CLICK",
              L"Plays a subtle quiet radio pip each time Push-to-Talk opens or releases. Off by "
              L"default to keep callouts clean."};
    case TooltipTarget::HudModeCycleBtn:
      return {L"IN-GAME CORNER HUD PILL",
              L"Click-through status pill over games (automatically hidden on Windows desktop "
              L"unless Focus Scope is Global). Muted Only keeps your screen clear until muted."};
    case TooltipTarget::HudCornerCycleBtn:
      return {L"HUD OVERLAY POSITION",
              L"Cycles which screen corner displays the click-through status pill to stay clear of "
              L"your game's minimap."};
    case TooltipTarget::CloseToTrayToggle:
      return {L"CLOSE [X] TO SYSTEM TRAY",
              L"On (default): Close [X] hides OpenMic to the system tray while Minimize [_] "
              L"minimizes to your taskbar. Off: Close [X] quits OpenMic."};
    case TooltipTarget::StartupToggle:
      return {L"LAUNCH ON WINDOWS STARTUP",
              L"Automatically starts OpenMic minimized in the system tray when you sign in to "
              L"Windows."};
    case TooltipTarget::HeaderStatePill:
      return {L"LIVE TRANSMISSION STATUS",
              L"Shows whether OpenMic is armed and listening, actively holding your PTT key "
              L"in-game, muted, or paused for text chat."};
    case TooltipTarget::HeaderScopeReadout:
      return {L"CURRENT FOREGROUND TARGET",
              L"Displays the focused target game executable (or Global mode) where auto-PTT is "
              L"allowed to transmit."};
    case TooltipTarget::ClickFilteredBadge:
      return {L"CLICK TRANSIENT REJECTED",
              L"Flashes when a sharp spike (like a keyboard clack or mouse click) exceeded Open dB "
              L"but was blocked by Smart VAD."};
    case TooltipTarget::VoiceConfidenceBadge:
      return {L"SPEECH CONFIDENCE SCORE",
              L"Real-time vocal band ratio and harmonic score (0-100%) distinguishing human speech "
              L"from clicks and fan hum."};
    case TooltipTarget::NoiseFloorBadge:
      return {L"ADAPTIVE NOISE FLOOR",
              L"Continuously estimated background room noise level (fans, AC, hum) used as "
              L"baseline by Smart Voice VAD."};
    case TooltipTarget::CurrentDbReadout:
      return {L"LIVE INPUT LEVEL (dBFS)",
              L"Current high-pass filtered microphone volume in decibels relative to full scale "
              L"(0 dB is digital maximum)."};
    case TooltipTarget::OscilloscopePlot:
      return {L"REAL-TIME VOICE OSCILLOSCOPE",
              L"4-second scrolling mic level history against your solid orange Open threshold and "
              L"dashed green Close threshold."};
    case TooltipTarget::LevelMeterStrip:
      return {L"INSTANTANEOUS & PEAK METER",
              L"Live volume bar with white peak-hold marker and vertical ticks showing your Open "
              L"and Close gate thresholds."};
    case TooltipTarget::ActiveTargetsBox:
      return {L"ACTIVE GAME FOCUS MONITOR",
              L"Shows live Fullscreen auto-detection status or your Target Games .exe allowlist. "
              L"Right-click removes the last added game or resets defaults."};
    case TooltipTarget::None:
      break;
  }
  return {};
}

// ============================================================================
// Studio Renderer
// ============================================================================

void UiRenderer::render_studio(DibSurface& surface, const UiViewModel& vm, float dpi_scale,
                               std::vector<UiHitRegion>* out_regions,
                               std::vector<UiTooltipRegion>* out_tooltips) {
  if (out_regions != nullptr) {
    out_regions->clear();
  }
  if (out_tooltips != nullptr) {
    out_tooltips->clear();
  }
  if (!surface.valid()) return;

  const float dpi = std::clamp(dpi_scale, 0.75f, 4.0f);
  impl_->ensure_fonts(dpi);

  auto sx = [dpi](float v) { return v * dpi; };
  auto srect = [dpi](float x, float y, float w, float h) -> RectF {
    return {x * dpi, y * dpi, w * dpi, h * dpi};
  };
  auto is_hot = [&vm](ControlId id) {
    return vm.hovered_control == id || vm.active_drag_control == id;
  };
  auto border_for = [&is_hot](ControlId id, Color base = kBorderHairline) {
    return is_hot(id) ? kBorderHover : base;
  };
  auto fill_for = [&is_hot](ControlId id, Color base = kControlBg) {
    return is_hot(id) ? kControlHoverBg : base;
  };

  // Build key for static chrome layer (everything except live oscilloscope/meter telemetry &
  // floating tooltip popover).
  Impl::StaticChromeKey chrome_key;
  chrome_key.config = vm.config;
  chrome_key.transmitting = vm.transmitting;
  chrome_key.muted = vm.muted;
  chrome_key.cough_muted = vm.cough_muted;
  chrome_key.chat_paused = vm.chat_paused;
  chrome_key.calibrating = vm.calibrating;
  chrome_key.cal_progress_milli =
      vm.calibrating ? static_cast<int>(std::lround(clamp01(vm.calibration_progress) * 1000.0f))
                     : 0;
  chrome_key.click_rejected = vm.click_rejected;
  chrome_key.device_connected = vm.device_connected;
  chrome_key.focused_fullscreen = vm.focused_fullscreen;
  chrome_key.bind_countdown_sec = vm.bind_countdown_sec;
  chrome_key.add_game_countdown_sec = vm.add_game_countdown_sec;
  chrome_key.active_device_name = vm.active_device_name;
  chrome_key.focused_exe_name = vm.focused_exe_name;
  chrome_key.hovered_control = vm.hovered_control;
  chrome_key.active_drag_control = vm.active_drag_control;
  chrome_key.capturing_ptt_key = vm.capturing_ptt_key;
  chrome_key.capturing_mute_key = vm.capturing_mute_key;
  chrome_key.status_toast = vm.status_toast;
  chrome_key.dpi_milli = static_cast<int>(std::lround(dpi * 1000.0f));
  chrome_key.width = surface.width;
  chrome_key.height = surface.height;

  const RectF scope_box = srect(28.0f, 112.0f, 624.0f, 92.0f);
  const RectF plot = srect(60.0f, 117.0f, 586.0f, 82.0f);
  const float track_x = sx(80.0f);
  const float track_w = sx(338.0f);
  const RectF meter_rect = {track_x, sx(211.0f), track_w, sx(10.0f)};

  auto db_to_plot_y = [&plot](float db) -> float {
    const float norm = clamp01((db - (-60.0f)) / 60.0f);
    return plot.y + plot.h - norm * plot.h;
  };
  auto db_to_meter_x = [track_x, track_w](float db) -> float {
    const float norm = clamp01((db - (-60.0f)) / 60.0f);
    return track_x + norm * track_w;
  };

  const bool need_rebuild_chrome = !impl_->has_cached_chrome || !impl_->static_chrome.valid() ||
                                   !(impl_->cached_chrome_key == chrome_key);

  if (need_rebuild_chrome) {
    if (!impl_->static_chrome.create(surface.width, surface.height)) {
      return;
    }
    DibSurface& chrome = impl_->static_chrome;
    impl_->cached_hit_regions.clear();
    impl_->cached_hit_regions.reserve(25);
    impl_->cached_tooltip_regions.clear();
    impl_->cached_tooltip_regions.reserve(34);

    auto emit_tooltip = [this](TooltipTarget target, RectF r) {
      if (target != TooltipTarget::None) {
        impl_->cached_tooltip_regions.push_back({target, r});
      }
    };
    auto emit_hit = [this, &emit_tooltip](ControlId id, RectF r) {
      impl_->cached_hit_regions.push_back({id, r});
      emit_tooltip(control_to_tooltip(id), r);
    };

    // Clear entire canvas with warm obsidian.
    fill_solid_opaque(chrome, kCanvasBg);

    // --------------------------------------------------------------------------
    // 1. HEADER STRIP (y = 12..74)
    // --------------------------------------------------------------------------
    Color state_accent = kAccentLive;
    Color state_bg = rgb(0x13, 0x22, 0x1A);
    Color state_border = rgb(0x23, 0x5E, 0x3D);
    std::wstring state_label = L"LISTENING";

    if (vm.muted) {
      state_accent = kAccentMuted;
      state_bg = rgb(0x29, 0x13, 0x15);
      state_border = rgb(0x7A, 0x28, 0x2D);
      state_label = L"MUTED";
    } else if (vm.cough_muted) {
      state_accent = kAccentMuted;
      state_bg = rgb(0x29, 0x13, 0x15);
      state_border = rgb(0x7A, 0x28, 0x2D);
      state_label = L"COUGH MUTED";
    } else if (vm.chat_paused) {
      state_accent = kAccentAmber;
      state_bg = rgb(0x28, 0x1F, 0x10);
      state_border = rgb(0x7D, 0x55, 0x16);
      state_label = L"CHAT PAUSED";
    } else if (vm.transmitting) {
      state_accent = kAccentTx;
      state_bg = rgb(0x2B, 0x18, 0x0E);
      state_border = rgb(0x9A, 0x3C, 0x08);
      state_label = L"TRANSMITTING [" + format_vk_label(vm.config.ptt_vk) + L"]";
    }

    // Wordmark + brand LED.
    draw_led_dot(chrome, sx(24.0f), sx(28.0f), sx(4.5f), state_accent, true);
    draw_text_gdi(chrome.dc, impl_->f_wordmark, kInkPrimary, srect(36.0f, 15.0f, 160.0f, 27.0f),
                  L"OPENMIC", DT_LEFT | DT_VCENTER);

    // Active scope readout underneath wordmark.
    const bool exe_is_target =
        !vm.focused_exe_name.empty() &&
        KeyController::exe_matches_target_list(vm.focused_exe_name, vm.config.target_games);
    std::wstring scope_line;
    Color scope_ink = kInkSecondary;
    if (vm.config.focus_scope == FocusScope::Global) {
      scope_line = L"SCOPE: GLOBAL";
    } else if (vm.config.focus_scope == FocusScope::Fullscreen) {
      if (vm.focused_fullscreen && !vm.focused_exe_name.empty()) {
        scope_line = L"FULLSCREEN: " + vm.focused_exe_name;
        scope_ink = rgb(0xB8, 0xB8, 0xB2);
      } else if (exe_is_target) {
        scope_line = L"TARGET: " + vm.focused_exe_name;
        scope_ink = rgb(0xB8, 0xB8, 0xB2);
      } else {
        scope_line = L"SCOPE: FULLSCREEN ONLY";
      }
    } else if (!vm.focused_exe_name.empty()) {
      scope_line = L"TARGET: " + vm.focused_exe_name;
      scope_ink = rgb(0xB8, 0xB8, 0xB2);
    } else {
      scope_line = L"TARGET: GAMES ONLY";
    }
    const RectF scope_readout_rect = srect(18.0f, 44.0f, 222.0f, 18.0f);
    emit_tooltip(TooltipTarget::HeaderScopeReadout, scope_readout_rect);
    draw_text_gdi(chrome.dc, impl_->f_mono_small, scope_ink, scope_readout_rect, scope_line,
                  DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);

    // Live state pill (center).
    const RectF state_pill = srect(248.0f, 19.0f, 264.0f, 36.0f);
    emit_tooltip(TooltipTarget::HeaderStatePill, state_pill);
    draw_rounded_rect(chrome, state_pill, sx(18.0f), state_bg, state_border, sx(1.0f));
    draw_led_dot(chrome, state_pill.x + sx(18.0f), state_pill.y + state_pill.h * 0.5f, sx(4.2f),
                 state_accent, true);
    draw_text_gdi(chrome.dc, impl_->f_label_bold, kInkPrimary,
                  {state_pill.x + sx(30.0f), state_pill.y, state_pill.w - sx(40.0f), state_pill.h},
                  state_label, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);

    // Tactile MUTE / UNMUTE button.
    const RectF mute_btn = srect(524.0f, 18.0f, 140.0f, 38.0f);
    emit_hit(ControlId::MuteToggleBtn, mute_btn);
    const Color mute_fill = vm.muted ? (is_hot(ControlId::MuteToggleBtn) ? rgb(0x4A, 0x1A, 0x1E)
                                                                         : rgb(0x39, 0x15, 0x18))
                                     : fill_for(ControlId::MuteToggleBtn, rgb(0x22, 0x22, 0x20));
    const Color mute_border =
        vm.muted ? (is_hot(ControlId::MuteToggleBtn) ? rgb(0xFF, 0x6B, 0x70) : kAccentMuted)
                 : border_for(ControlId::MuteToggleBtn, rgb(0x3B, 0x3B, 0x37));
    draw_rounded_rect(chrome, mute_btn, sx(5.0f), mute_fill, mute_border, sx(1.0f));
    draw_led_dot(chrome, mute_btn.x + sx(18.0f), mute_btn.y + mute_btn.h * 0.5f, sx(4.0f),
                 vm.muted ? kAccentMuted : kInkSecondary, vm.muted);
    draw_text_gdi(chrome.dc, impl_->f_label_bold, kInkPrimary,
                  {mute_btn.x + sx(28.0f), mute_btn.y, mute_btn.w - sx(36.0f), mute_btn.h},
                  vm.muted ? L"UNMUTE" : L"MUTE MIC", DT_CENTER | DT_VCENTER);

    // Subtle header divider.
    draw_hline(chrome, sx(16.0f), sx(664.0f), sx(72.0f), kBorderSubtle);

    // --------------------------------------------------------------------------
    // 2. OSCILLOSCOPE & DUAL-THRESHOLD STAGE (static backdrop + sliders)
    // --------------------------------------------------------------------------
    const RectF scope_card = srect(16.0f, 82.0f, 648.0f, 200.0f);
    draw_rounded_rect(chrome, scope_card, sx(6.0f), kCardBg, kBorderHairline, sx(1.0f));

    draw_text_gdi(chrome.dc, impl_->f_section, kInkSecondary, srect(28.0f, 89.0f, 220.0f, 18.0f),
                  L"INPUT MONITOR & GATE", DT_LEFT | DT_VCENTER);

    // Register tooltip hit regions for dynamic telemetry badges & scope elements.
    if (vm.click_rejected) {
      emit_tooltip(TooltipTarget::ClickFilteredBadge, srect(274.0f, 89.0f, 108.0f, 18.0f));
    }
    emit_tooltip(TooltipTarget::VoiceConfidenceBadge, srect(388.0f, 89.0f, 84.0f, 18.0f));
    emit_tooltip(TooltipTarget::NoiseFloorBadge, srect(478.0f, 89.0f, 96.0f, 18.0f));
    emit_tooltip(TooltipTarget::CurrentDbReadout, srect(578.0f, 88.0f, 74.0f, 20.0f));
    emit_tooltip(TooltipTarget::OscilloscopePlot, scope_box);
    emit_tooltip(TooltipTarget::LevelMeterStrip, srect(28.0f, 210.0f, 462.0f, 13.0f));

    // Bake static oscilloscope frame, gridlines, dB scale labels, and LEVEL trough once.
    draw_rounded_rect(chrome, scope_box, sx(4.0f), kRecessedBg, kBorderSubtle, sx(1.0f));
    for (int i = 1; i <= 5; ++i) {
      const float gx = plot.x + plot.w * (static_cast<float>(i) / 6.0f);
      draw_vline(chrome, gx, plot.y, plot.y + plot.h, rgb(0x16, 0x16, 0x14));
    }
    constexpr std::array<int, 4> kGridDbs = {-12, -24, -36, -48};
    for (int db_val : kGridDbs) {
      const float gy = db_to_plot_y(static_cast<float>(db_val));
      draw_hline(chrome, plot.x, plot.x + plot.w, gy, rgb(0x1C, 0x1C, 0x1A));
      wchar_t gbuf[12]{};
      std::swprintf(gbuf, 12, L"%d", db_val);
      draw_text_gdi(chrome.dc, impl_->f_mono_tiny, kInkDim,
                    {scope_box.x + sx(4.0f), gy - sx(6.0f), sx(24.0f), sx(12.0f)}, gbuf,
                    DT_RIGHT | DT_VCENTER);
    }
    draw_text_gdi(chrome.dc, impl_->f_mono_tiny, kInkDim, srect(28.0f, 210.0f, 48.0f, 12.0f),
                  L"LEVEL", DT_LEFT | DT_VCENTER);
    draw_rounded_rect(chrome, meter_rect, sx(3.0f), kRecessedBg, kBorderSubtle, sx(1.0f));

    // Helper to draw aligned threshold slider row.
    auto draw_threshold_slider = [&](ControlId id, RectF row_rect, const wchar_t* label,
                                     float db_val, Color accent) {
      emit_hit(id, row_rect);
      const bool hot = is_hot(id);
      if (hot) {
        draw_rounded_rect(chrome, row_rect, sx(4.0f), rgb(0x1C, 0x1C, 0x1A), kBorderSubtle,
                          sx(1.0f));
      }
      draw_text_gdi(chrome.dc, impl_->f_micro, accent,
                    {row_rect.x + sx(2.0f), row_rect.y, sx(46.0f), row_rect.h}, label,
                    DT_LEFT | DT_VCENTER);

      const float cy = row_rect.y + row_rect.h * 0.5f;
      const RectF track = {track_x, cy - sx(2.5f), track_w, sx(5.0f)};
      draw_rounded_rect(chrome, track, sx(2.5f), kTrackTrough, rgb(0, 0, 0, 0), 0.0f);

      const float thumb_x = db_to_meter_x(db_val);
      const float fill_w = std::max(0.0f, thumb_x - track.x);
      if (fill_w > 0.5f) {
        draw_rounded_rect(chrome, {track.x, track.y, fill_w, track.h}, sx(2.5f),
                          lerp_color(kTrackTrough, accent, 0.65f), rgb(0, 0, 0, 0), 0.0f);
      }

      const float thumb_w = sx(10.0f);
      const float thumb_h = sx(14.0f);
      const RectF thumb = {thumb_x - thumb_w * 0.5f, cy - thumb_h * 0.5f, thumb_w, thumb_h};
      draw_rounded_rect(chrome, thumb, sx(3.0f), hot ? kInkPrimary : accent,
                        hot ? accent : kInkPrimary, sx(1.0f));

      draw_text_gdi(chrome.dc, impl_->f_mono_small, kInkPrimary,
                    {track_x + track_w + sx(6.0f), row_rect.y, sx(66.0f), row_rect.h},
                    format_db(db_val, 1), DT_RIGHT | DT_VCENTER);
    };

    draw_threshold_slider(ControlId::OpenThresholdSlider, srect(28.0f, 225.0f, 462.0f, 22.0f),
                          L"OPEN", vm.config.open_threshold_db, kAccentTx);
    draw_threshold_slider(ControlId::CloseThresholdSlider, srect(28.0f, 250.0f, 462.0f, 22.0f),
                          L"CLOSE", vm.config.close_threshold_db, kAccentLive);

    // AUTO-CALIBRATE (3s) tactile hardware button.
    const RectF cal_btn = srect(502.0f, 213.0f, 150.0f, 59.0f);
    emit_hit(ControlId::AutoCalibrateBtn, cal_btn);
    {
      const bool hot = is_hot(ControlId::AutoCalibrateBtn);
      const Color cal_bg = vm.calibrating ? rgb(0x28, 0x1E, 0x0D)
                                          : (hot ? rgb(0x26, 0x20, 0x15) : rgb(0x1B, 0x18, 0x12));
      const Color cal_border =
          vm.calibrating ? kAccentAmber : (hot ? kAccentAmber : rgb(0x4E, 0x3B, 0x1A));
      draw_rounded_rect(chrome, cal_btn, sx(5.0f), cal_bg, cal_border, sx(1.0f));

      if (vm.calibrating) {
        const float prog = clamp01(vm.calibration_progress);
        const RectF prog_bar = {cal_btn.x + sx(8.0f), cal_btn.y + cal_btn.h - sx(10.0f),
                                cal_btn.w - sx(16.0f), sx(4.0f)};
        draw_rounded_rect(chrome, prog_bar, sx(2.0f), kTrackTrough, rgb(0, 0, 0, 0), 0.0f);
        if (prog > 0.01f) {
          draw_rounded_rect(chrome, {prog_bar.x, prog_bar.y, prog_bar.w * prog, prog_bar.h},
                            sx(2.0f), kAccentAmber, rgb(0, 0, 0, 0), 0.0f);
        }
        draw_text_gdi(chrome.dc, impl_->f_label_bold, kAccentAmber,
                      {cal_btn.x, cal_btn.y + sx(7.0f), cal_btn.w, sx(18.0f)}, L"CALIBRATING...",
                      DT_CENTER | DT_VCENTER);
        wchar_t pbuf[16]{};
        std::swprintf(pbuf, 16, L"%d%%", static_cast<int>(std::lround(prog * 100.0f)));
        draw_text_gdi(chrome.dc, impl_->f_mono_small, kInkPrimary,
                      {cal_btn.x, cal_btn.y + sx(25.0f), cal_btn.w, sx(18.0f)}, pbuf,
                      DT_CENTER | DT_VCENTER);
      } else {
        draw_text_gdi(chrome.dc, impl_->f_label_bold, kInkPrimary,
                      {cal_btn.x, cal_btn.y + sx(10.0f), cal_btn.w, sx(20.0f)}, L"AUTO-CALIBRATE",
                      DT_CENTER | DT_VCENTER);
        draw_text_gdi(chrome.dc, impl_->f_mono_tiny, rgb(0xD4, 0x9B, 0x3A),
                      {cal_btn.x, cal_btn.y + sx(32.0f), cal_btn.w, sx(16.0f)}, L"3s NOISE FLOOR",
                      DT_CENTER | DT_VCENTER);
      }
    }

    // --------------------------------------------------------------------------
    // 3. VOICE DETECTION & AUDIO INPUT CARD (y = 292..436)
    // --------------------------------------------------------------------------
    const RectF voice_card = srect(16.0f, 292.0f, 648.0f, 144.0f);
    draw_rounded_rect(chrome, voice_card, sx(6.0f), kCardBg, kBorderHairline, sx(1.0f));
    draw_text_gdi(chrome.dc, impl_->f_section, kInkSecondary, srect(28.0f, 299.0f, 300.0f, 16.0f),
                  L"VOICE DETECTION & AUDIO INPUT", DT_LEFT | DT_VCENTER);

    // VadModeToggle
    const RectF vad_btn = srect(28.0f, 321.0f, 198.0f, 48.0f);
    emit_hit(ControlId::VadModeToggle, vad_btn);
    {
      const bool smart = (vm.config.vad_mode == VadMode::SmartVoice);
      draw_rounded_rect(
          chrome, vad_btn, sx(4.0f), fill_for(ControlId::VadModeToggle),
          border_for(ControlId::VadModeToggle, smart ? rgb(0x23, 0x5A, 0x3A) : kBorderHairline),
          sx(1.0f));
      draw_text_gdi(chrome.dc, impl_->f_micro, kInkSecondary,
                    {vad_btn.x + sx(10.0f), vad_btn.y + sx(5.0f), vad_btn.w - sx(20.0f), sx(14.0f)},
                    L"VAD ENGINE", DT_LEFT | DT_VCENTER);
      draw_led_dot(chrome, vad_btn.x + sx(16.0f), vad_btn.y + sx(32.0f), sx(3.8f),
                   smart ? kAccentLive : kAccentAmber, smart);
      draw_text_gdi(
          chrome.dc, impl_->f_label_bold, kInkPrimary,
          {vad_btn.x + sx(26.0f), vad_btn.y + sx(21.0f), vad_btn.w - sx(34.0f), sx(22.0f)},
          smart ? L"SMART VOICE VAD" : L"RAW dB GATE", DT_LEFT | DT_VCENTER);
    }

    auto draw_card_slider = [&](ControlId id, RectF rect, const wchar_t* title,
                                const std::wstring& value_text, float norm, Color accent) {
      emit_hit(id, rect);
      const bool hot = is_hot(id);
      draw_rounded_rect(chrome, rect, sx(4.0f), fill_for(id), border_for(id), sx(1.0f));
      draw_text_gdi(chrome.dc, impl_->f_micro, kInkSecondary,
                    {rect.x + sx(10.0f), rect.y + sx(6.0f), rect.w * 0.56f, sx(16.0f)}, title,
                    DT_LEFT | DT_VCENTER);
      draw_text_gdi(
          chrome.dc, impl_->f_mono_small, kInkPrimary,
          {rect.x + rect.w * 0.50f, rect.y + sx(6.0f), rect.w * 0.50f - sx(10.0f), sx(16.0f)},
          value_text, DT_RIGHT | DT_VCENTER);

      const float tx = rect.x + sx(12.0f);
      const float tw = rect.w - sx(24.0f);
      const float ty = rect.y + sx(33.0f);
      draw_rounded_rect(chrome, {tx, ty - sx(2.5f), tw, sx(5.0f)}, sx(2.5f), kTrackTrough,
                        rgb(0, 0, 0, 0), 0.0f);
      const float clamped_n = clamp01(norm);
      const float thumb_x = tx + clamped_n * tw;
      if (thumb_x - tx > 0.5f) {
        draw_rounded_rect(chrome, {tx, ty - sx(2.5f), thumb_x - tx, sx(5.0f)}, sx(2.5f),
                          lerp_color(kTrackTrough, accent, 0.72f), rgb(0, 0, 0, 0), 0.0f);
      }
      draw_circle_aa(chrome, thumb_x, ty, sx(hot ? 6.0f : 5.2f), hot ? kInkPrimary : accent);
      draw_circle_aa(chrome, thumb_x, ty, sx(2.0f), kCardBg);
    };

    {
      wchar_t hbuf[24]{};
      std::swprintf(hbuf, 24, L"%d ms", vm.config.hold_ms);
      const float norm = (static_cast<float>(vm.config.hold_ms) - 50.0f) / (1500.0f - 50.0f);
      draw_card_slider(ControlId::HoldMsSlider, srect(238.0f, 321.0f, 201.0f, 48.0f), L"HOLD TAIL",
                       hbuf, norm, kAccentTx);
    }
    {
      wchar_t cbuf[24]{};
      if (vm.config.attack_confirm_ms <= 0) {
        std::swprintf(cbuf, 24, L"0 ms (OFF)");
      } else {
        std::swprintf(cbuf, 24, L"%d ms", vm.config.attack_confirm_ms);
      }
      const float norm = static_cast<float>(vm.config.attack_confirm_ms) / 60.0f;
      draw_card_slider(ControlId::ClickFilterSlider, srect(451.0f, 321.0f, 201.0f, 48.0f),
                       L"CLICK FILTER", cbuf, norm, kAccentAmber);
    }

    // Row 2: DeviceCycleBtn & ChannelCycleBtn.
    const RectF dev_btn = srect(28.0f, 379.0f, 412.0f, 45.0f);
    emit_hit(ControlId::DeviceCycleBtn, dev_btn);
    {
      draw_rounded_rect(chrome, dev_btn, sx(4.0f), fill_for(ControlId::DeviceCycleBtn),
                        border_for(ControlId::DeviceCycleBtn), sx(1.0f));
      draw_led_dot(chrome, dev_btn.x + sx(14.0f), dev_btn.y + sx(12.0f), sx(3.0f),
                   vm.device_connected ? kAccentLive : kAccentMuted, vm.device_connected);
      draw_text_gdi(chrome.dc, impl_->f_micro, kInkSecondary,
                    {dev_btn.x + sx(22.0f), dev_btn.y + sx(5.0f), sx(180.0f), sx(14.0f)},
                    L"INPUT MICROPHONE", DT_LEFT | DT_VCENTER);
      draw_text_gdi(
          chrome.dc, impl_->f_mono_tiny, kInkDim,
          {dev_btn.x + dev_btn.w - sx(100.0f), dev_btn.y + sx(5.0f), sx(90.0f), sx(14.0f)},
          L"CYCLE [CLICK]", DT_RIGHT | DT_VCENTER);
      const std::wstring dev_name =
          vm.active_device_name.empty() ? L"System Default Microphone" : vm.active_device_name;
      draw_text_gdi(
          chrome.dc, impl_->f_mono, kInkPrimary,
          {dev_btn.x + sx(10.0f), dev_btn.y + sx(21.0f), dev_btn.w - sx(20.0f), sx(20.0f)},
          dev_name, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }

    const RectF ch_btn = srect(452.0f, 379.0f, 200.0f, 45.0f);
    emit_hit(ControlId::ChannelCycleBtn, ch_btn);
    {
      draw_rounded_rect(chrome, ch_btn, sx(4.0f), fill_for(ControlId::ChannelCycleBtn),
                        border_for(ControlId::ChannelCycleBtn), sx(1.0f));
      draw_text_gdi(chrome.dc, impl_->f_micro, kInkSecondary,
                    {ch_btn.x + sx(10.0f), ch_btn.y + sx(5.0f), ch_btn.w - sx(20.0f), sx(14.0f)},
                    L"INPUT CHANNEL", DT_LEFT | DT_VCENTER);
      draw_text_gdi(chrome.dc, impl_->f_mono_bold, kInkPrimary,
                    {ch_btn.x + sx(10.0f), ch_btn.y + sx(21.0f), ch_btn.w - sx(20.0f), sx(20.0f)},
                    format_channel_mode(vm.config.channel_mode),
                    DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }

    // --------------------------------------------------------------------------
    // 4. KEYBINDS & TARGET GAMES CARD (y = 446..626)
    // --------------------------------------------------------------------------
    const RectF keys_card = srect(16.0f, 446.0f, 648.0f, 180.0f);
    draw_rounded_rect(chrome, keys_card, sx(6.0f), kCardBg, kBorderHairline, sx(1.0f));
    draw_text_gdi(chrome.dc, impl_->f_section, kInkSecondary, srect(28.0f, 453.0f, 300.0f, 16.0f),
                  L"KEYBINDS & TARGET GAMES", DT_LEFT | DT_VCENTER);

    auto draw_keybind_btn = [&](ControlId id, RectF rect, const wchar_t* prefix, uint32_t vk,
                                bool capturing, Color cap_accent) {
      emit_hit(id, rect);
      const Color bg = capturing ? rgb(0x2C, 0x19, 0x0E) : fill_for(id);
      const Color bd = capturing ? cap_accent : border_for(id);
      draw_rounded_rect(chrome, rect, sx(4.0f), bg, bd, sx(1.0f));
      draw_text_gdi(chrome.dc, impl_->f_micro, kInkSecondary,
                    {rect.x + sx(10.0f), rect.y, sx(68.0f), rect.h}, prefix, DT_LEFT | DT_VCENTER);
      const RectF cap = {rect.x + sx(82.0f), rect.y + sx(7.0f), rect.w - sx(92.0f),
                         rect.h - sx(14.0f)};
      draw_rounded_rect(chrome, cap, sx(3.0f), kRecessedBg,
                        capturing ? cap_accent : kBorderHairline, sx(1.0f));
      draw_text_gdi(chrome.dc, impl_->f_mono_bold, capturing ? cap_accent : kInkPrimary, cap,
                    capturing ? L"PRESS KEY..." : format_vk_label(vk),
                    DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
    };

    auto draw_action_btn = [&](ControlId id, RectF rect, const std::wstring& label, bool active,
                               Color active_accent = kAccentTx) {
      emit_hit(id, rect);
      const Color bg = active ? lerp_color(kControlBg, active_accent, 0.16f) : fill_for(id);
      const Color bd = active ? active_accent : border_for(id);
      draw_rounded_rect(chrome, rect, sx(4.0f), bg, bd, sx(1.0f));
      draw_text_gdi(chrome.dc, impl_->f_label_bold, active ? active_accent : kInkPrimary, rect,
                    label, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
    };

    auto draw_toggle_btn = [&](ControlId id, RectF rect, const wchar_t* label, bool on,
                               Color on_color = kAccentLive) {
      emit_hit(id, rect);
      const Color bd =
          border_for(id, on ? lerp_color(kBorderHairline, on_color, 0.45f) : kBorderHairline);
      draw_rounded_rect(chrome, rect, sx(4.0f), fill_for(id), bd, sx(1.0f));
      draw_led_dot(chrome, rect.x + sx(14.0f), rect.y + rect.h * 0.5f, sx(3.5f),
                   on ? on_color : kInkDim, on);
      draw_text_gdi(chrome.dc, impl_->f_label_bold, on ? kInkPrimary : kInkSecondary,
                    {rect.x + sx(24.0f), rect.y, rect.w - sx(30.0f), rect.h}, label,
                    DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    };

    // Row 1: PTT Key, USE F13, BIND IN GAME (3s).
    draw_keybind_btn(ControlId::PttKeyBindBtn, srect(28.0f, 475.0f, 260.0f, 40.0f), L"PTT KEY",
                     vm.config.ptt_vk, vm.capturing_ptt_key, kAccentTx);
    {
      const RectF f13_rect = srect(298.0f, 475.0f, 130.0f, 40.0f);
      const bool is_f13 = (vm.config.ptt_vk == VK_F13);
      emit_hit(ControlId::PttF13Btn, f13_rect);
      draw_rounded_rect(
          chrome, f13_rect, sx(4.0f),
          fill_for(ControlId::PttF13Btn, is_f13 ? rgb(0x21, 0x21, 0x1F) : kControlBg),
          border_for(ControlId::PttF13Btn, is_f13 ? rgb(0x4A, 0x4A, 0x45) : kBorderHairline),
          sx(1.0f));
      if (is_f13) {
        draw_led_dot(chrome, f13_rect.x + sx(18.0f), f13_rect.y + f13_rect.h * 0.5f, sx(3.2f),
                     kAccentLive, false);
        draw_text_gdi(chrome.dc, impl_->f_label_bold, kInkPrimary,
                      {f13_rect.x + sx(24.0f), f13_rect.y, f13_rect.w - sx(32.0f), f13_rect.h},
                      L"USE F13", DT_CENTER | DT_VCENTER);
      } else {
        draw_text_gdi(chrome.dc, impl_->f_label_bold, kInkPrimary, f13_rect, L"USE F13",
                      DT_CENTER | DT_VCENTER);
      }
    }
    {
      std::wstring bind_lbl = L"BIND IN GAME (3s)";
      if (vm.bind_countdown_sec > 0) {
        bind_lbl = L"SENDING IN " + std::to_wstring(vm.bind_countdown_sec) + L"s...";
      }
      draw_action_btn(ControlId::BindInGameBtn, srect(438.0f, 475.0f, 214.0f, 40.0f), bind_lbl,
                      vm.bind_countdown_sec > 0, kAccentAmber);
    }

    // Row 2: MUTE Key, SAME AS PTT, SWALLOW KEY, CHAT GUARD.
    draw_keybind_btn(ControlId::MuteKeyBindBtn, srect(28.0f, 523.0f, 186.0f, 40.0f), L"MUTE KEY",
                     vm.config.mute_vk, vm.capturing_mute_key, kAccentMuted);
    draw_action_btn(ControlId::SameAsPttBtn, srect(224.0f, 523.0f, 134.0f, 40.0f), L"SAME AS PTT",
                    vm.config.mute_vk != 0 && vm.config.mute_vk == vm.config.ptt_vk, kAccentLive);
    draw_toggle_btn(ControlId::SwallowKeyToggle, srect(368.0f, 523.0f, 137.0f, 40.0f),
                    L"SWALLOW KEY", vm.config.swallow_mute_key);
    draw_toggle_btn(ControlId::ChatGuardToggle, srect(515.0f, 523.0f, 137.0f, 40.0f), L"CHAT GUARD",
                    vm.config.chat_guard_enter);

    // Row 3: FOCUS SCOPE, + ADD GAME (3s), Target List / Fullscreen Status Preview.
    const RectF scope_btn = srect(28.0f, 571.0f, 166.0f, 43.0f);
    emit_hit(ControlId::FocusScopeToggle, scope_btn);
    {
      const bool scoped = (vm.config.focus_scope != FocusScope::Global);
      const wchar_t* scope_btn_label = L"GLOBAL";
      if (vm.config.focus_scope == FocusScope::Fullscreen) {
        scope_btn_label = L"FULLSCREEN";
      } else if (vm.config.focus_scope == FocusScope::TargetGamesOnly) {
        scope_btn_label = L"TARGET GAMES";
      }
      draw_rounded_rect(chrome, scope_btn, sx(4.0f), fill_for(ControlId::FocusScopeToggle),
                        border_for(ControlId::FocusScopeToggle,
                                   scoped ? rgb(0x23, 0x5A, 0x3A) : rgb(0x5C, 0x45, 0x1A)),
                        sx(1.0f));
      draw_text_gdi(
          chrome.dc, impl_->f_micro, kInkSecondary,
          {scope_btn.x + sx(10.0f), scope_btn.y + sx(5.0f), scope_btn.w - sx(20.0f), sx(13.0f)},
          L"FOCUS SCOPE", DT_LEFT | DT_VCENTER);
      draw_led_dot(chrome, scope_btn.x + sx(15.0f), scope_btn.y + sx(29.5f), sx(3.5f),
                   scoped ? kAccentLive : kAccentAmber, true);
      draw_text_gdi(
          chrome.dc, impl_->f_label_bold, kInkPrimary,
          {scope_btn.x + sx(25.0f), scope_btn.y + sx(20.5f), scope_btn.w - sx(32.0f), sx(18.0f)},
          scope_btn_label, DT_LEFT | DT_VCENTER);
    }

    {
      std::wstring add_lbl = L"+ ADD GAME (3s)";
      if (vm.add_game_countdown_sec > 0) {
        add_lbl = L"CAPTURE IN " + std::to_wstring(vm.add_game_countdown_sec) + L"s...";
      }
      draw_action_btn(ControlId::AddFocusedGameBtn, srect(204.0f, 571.0f, 152.0f, 43.0f), add_lbl,
                      vm.add_game_countdown_sec > 0, kAccentAmber);
    }

    const RectF target_box = srect(366.0f, 571.0f, 286.0f, 43.0f);
    emit_tooltip(TooltipTarget::ActiveTargetsBox, target_box);
    const bool fullscreen_matched = (vm.config.focus_scope == FocusScope::Fullscreen) &&
                                    vm.focused_fullscreen && !vm.focused_exe_name.empty();
    const bool target_matched = (vm.config.focus_scope == FocusScope::TargetGamesOnly ||
                                 vm.config.focus_scope == FocusScope::Fullscreen) &&
                                exe_is_target;
    const bool box_matched = fullscreen_matched || target_matched;
    draw_rounded_rect(chrome, target_box, sx(4.0f), kRecessedBg,
                      box_matched ? rgb(0x23, 0x5A, 0x3A) : kBorderSubtle, sx(1.0f));
    {
      if (vm.config.focus_scope == FocusScope::Fullscreen) {
        if (fullscreen_matched || target_matched) {
          draw_led_dot(chrome, target_box.x + sx(14.0f), target_box.y + sx(12.0f), sx(3.0f),
                       kAccentLive, true);
          const std::wstring fs_hdr =
              (fullscreen_matched ? L"FULLSCREEN ACTIVE: " : L"TARGET ACTIVE: ") +
              vm.focused_exe_name;
          draw_text_gdi(chrome.dc, impl_->f_mono_tiny, kAccentLive,
                        {target_box.x + sx(22.0f), target_box.y + sx(5.0f),
                         target_box.w - sx(32.0f), sx(14.0f)},
                        fs_hdr, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
          draw_text_gdi(chrome.dc, impl_->f_mono_small, rgb(0xBE, 0xBE, 0xB8),
                        {target_box.x + sx(10.0f), target_box.y + sx(20.0f),
                         target_box.w - sx(20.0f), sx(18.0f)},
                        fullscreen_matched ? L"Auto-detected fullscreen / borderless app"
                                           : L"Matched Target Games list (windowed)",
                        DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
        } else {
          draw_text_gdi(chrome.dc, impl_->f_mono_tiny, kInkSecondary,
                        {target_box.x + sx(10.0f), target_box.y + sx(5.0f),
                         target_box.w - sx(20.0f), sx(14.0f)},
                        L"FULLSCREEN AUTO-DETECT ARMED", DT_LEFT | DT_VCENTER);
          draw_text_gdi(chrome.dc, impl_->f_mono_small, rgb(0xBE, 0xBE, 0xB8),
                        {target_box.x + sx(10.0f), target_box.y + sx(20.0f),
                         target_box.w - sx(20.0f), sx(18.0f)},
                        L"Mic & HUD sleep on Windows desktop",
                        DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
        }
      } else {
        if (target_matched) {
          draw_led_dot(chrome, target_box.x + sx(14.0f), target_box.y + sx(12.0f), sx(3.0f),
                       kAccentLive, true);
          const std::wstring matched_hdr = L"ACTIVE TARGET: " + vm.focused_exe_name + L" (MATCHED)";
          draw_text_gdi(chrome.dc, impl_->f_mono_tiny, kAccentLive,
                        {target_box.x + sx(22.0f), target_box.y + sx(5.0f),
                         target_box.w - sx(32.0f), sx(14.0f)},
                        matched_hdr, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
        } else {
          wchar_t hdr[48]{};
          if (vm.config.focus_scope == FocusScope::Global) {
            std::swprintf(hdr, 48, L"ALL WINDOWS ACTIVE (%zu SAVED)",
                          vm.config.target_games.size());
          } else {
            std::swprintf(hdr, 48, L"ACTIVE TARGETS (%zu)", vm.config.target_games.size());
          }
          draw_text_gdi(chrome.dc, impl_->f_mono_tiny, kInkSecondary,
                        {target_box.x + sx(10.0f), target_box.y + sx(5.0f),
                         target_box.w - sx(20.0f), sx(14.0f)},
                        hdr, DT_LEFT | DT_VCENTER);
        }

        std::wstring joined;
        for (size_t i = 0; i < vm.config.target_games.size(); ++i) {
          if (i > 0) joined += L", ";
          joined += vm.config.target_games[i];
        }
        if (joined.empty()) joined = L"(none configured)";
        draw_text_gdi(chrome.dc, impl_->f_mono_small, rgb(0xBE, 0xBE, 0xB8),
                      {target_box.x + sx(10.0f), target_box.y + sx(20.0f), target_box.w - sx(20.0f),
                       sx(18.0f)},
                      joined, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
      }
    }

    // --------------------------------------------------------------------------
    // 5. AUDIO CUES, HUD & SYSTEM CARD (y = 636..734)
    // --------------------------------------------------------------------------
    const RectF sys_card = srect(16.0f, 636.0f, 648.0f, 98.0f);
    draw_rounded_rect(chrome, sys_card, sx(6.0f), kCardBg, kBorderHairline, sx(1.0f));
    draw_text_gdi(chrome.dc, impl_->f_section, kInkSecondary, srect(28.0f, 642.0f, 300.0f, 15.0f),
                  L"AUDIO CUES, HUD & SYSTEM", DT_LEFT | DT_VCENTER);

    // Row 1: CueVolumeSlider, TestSoundBtn, PttClickCueToggle.
    const RectF vol_rect = srect(28.0f, 660.0f, 344.0f, 30.0f);
    emit_hit(ControlId::CueVolumeSlider, vol_rect);
    {
      const bool hot = is_hot(ControlId::CueVolumeSlider);
      draw_rounded_rect(chrome, vol_rect, sx(4.0f), fill_for(ControlId::CueVolumeSlider),
                        border_for(ControlId::CueVolumeSlider), sx(1.0f));
      draw_text_gdi(chrome.dc, impl_->f_micro, kInkSecondary,
                    {vol_rect.x + sx(10.0f), vol_rect.y, sx(56.0f), vol_rect.h}, L"CUE VOL",
                    DT_LEFT | DT_VCENTER);

      const float tx = vol_rect.x + sx(68.0f);
      const float tw = vol_rect.w - sx(122.0f);
      const float cy = vol_rect.y + vol_rect.h * 0.5f;
      draw_rounded_rect(chrome, {tx, cy - sx(2.5f), tw, sx(5.0f)}, sx(2.5f), kTrackTrough,
                        rgb(0, 0, 0, 0), 0.0f);
      const float norm = clamp01(static_cast<float>(vm.config.cue_volume_pct) / 100.0f);
      const float thumb_x = tx + norm * tw;
      if (thumb_x - tx > 0.5f) {
        draw_rounded_rect(chrome, {tx, cy - sx(2.5f), thumb_x - tx, sx(5.0f)}, sx(2.5f),
                          lerp_color(kTrackTrough, kInkPrimary, 0.72f), rgb(0, 0, 0, 0), 0.0f);
      }
      draw_circle_aa(chrome, thumb_x, cy, sx(hot ? 5.8f : 5.0f), hot ? kAccentTx : kInkPrimary);
      draw_circle_aa(chrome, thumb_x, cy, sx(1.8f), kCardBg);

      wchar_t vbuf[16]{};
      std::swprintf(vbuf, 16, L"%d%%", std::clamp(vm.config.cue_volume_pct, 0, 100));
      draw_text_gdi(chrome.dc, impl_->f_mono_small, kInkPrimary,
                    {vol_rect.x + vol_rect.w - sx(48.0f), vol_rect.y, sx(38.0f), vol_rect.h}, vbuf,
                    DT_RIGHT | DT_VCENTER);
    }

    draw_action_btn(ControlId::TestSoundBtn, srect(382.0f, 660.0f, 126.0f, 30.0f), L"TEST CUE",
                    false);
    draw_toggle_btn(ControlId::PttClickCueToggle, srect(518.0f, 660.0f, 134.0f, 30.0f),
                    L"PTT CLICK", vm.config.ptt_click_cue);

    // Row 2: HudModeCycleBtn, HudCornerCycleBtn, CloseToTrayToggle, StartupToggle.
    const RectF hud_mode_btn = srect(28.0f, 696.0f, 166.0f, 30.0f);
    emit_hit(ControlId::HudModeCycleBtn, hud_mode_btn);
    {
      const Color dot_col = vm.config.hud_mode == HudMode::Off      ? kInkDim
                            : vm.config.hud_mode == HudMode::Always ? kAccentLive
                                                                    : kAccentMuted;
      draw_rounded_rect(chrome, hud_mode_btn, sx(4.0f), fill_for(ControlId::HudModeCycleBtn),
                        border_for(ControlId::HudModeCycleBtn), sx(1.0f));
      draw_led_dot(chrome, hud_mode_btn.x + sx(14.0f), hud_mode_btn.y + hud_mode_btn.h * 0.5f,
                   sx(3.5f), dot_col, vm.config.hud_mode != HudMode::Off);
      draw_text_gdi(
          chrome.dc, impl_->f_label_bold, kInkPrimary,
          {hud_mode_btn.x + sx(25.0f), hud_mode_btn.y, hud_mode_btn.w - sx(33.0f), hud_mode_btn.h},
          format_hud_mode(vm.config.hud_mode), DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }

    draw_action_btn(ControlId::HudCornerCycleBtn, srect(202.0f, 696.0f, 144.0f, 30.0f),
                    format_hud_corner(vm.config.hud_corner), false);
    draw_toggle_btn(ControlId::CloseToTrayToggle, srect(354.0f, 696.0f, 144.0f, 30.0f),
                    L"CLOSE TO TRAY", vm.config.close_to_tray);
    draw_toggle_btn(ControlId::StartupToggle, srect(506.0f, 696.0f, 146.0f, 30.0f),
                    L"RUN AT STARTUP", vm.config.launch_at_startup);

    // --------------------------------------------------------------------------
    // 6. BOTTOM STATUS / TOAST STRIP (y = 738..758)
    // --------------------------------------------------------------------------
    if (!vm.status_toast.empty()) {
      draw_led_dot(chrome, sx(22.0f), sx(748.0f), sx(3.0f), kAccentAmber, true);
      draw_text_gdi(chrome.dc, impl_->f_mono_small, rgb(0xE8, 0xE8, 0xE2),
                    srect(32.0f, 738.0f, 632.0f, 20.0f), vm.status_toast,
                    DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    } else {
      const std::wstring footer_hint = vm.config.close_to_tray
                                           ? L"OPENMIC STUDIO v1.0.0  \u00B7  MINIMIZE [_] TO "
                                             L"TASKBAR  \u00B7  CLOSE [X] HIDES TO SYSTEM TRAY"
                                           : L"OPENMIC STUDIO v1.0.0  \u00B7  MINIMIZE [_] TO "
                                             L"TASKBAR  \u00B7  CLOSE [X] QUITS APP";
      draw_text_gdi(chrome.dc, impl_->f_mono_tiny, rgb(0x6E, 0x6E, 0x68),
                    srect(18.0f, 738.0f, 646.0f, 20.0f), footer_hint,
                    DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    }

    // Restore 0xFF alpha once across the static chrome layer.
    const size_t total_px = static_cast<size_t>(chrome.width) * static_cast<size_t>(chrome.height);
    for (size_t i = 0; i < total_px; ++i) {
      chrome.pixels[i] |= 0xFF000000u;
    }
    impl_->cached_chrome_key = std::move(chrome_key);
    impl_->has_cached_chrome = true;
  }

  // Determine whether a floating tooltip popover will render this frame.
  const TooltipTarget active_tip = (vm.hovered_tooltip != TooltipTarget::None)
                                       ? vm.hovered_tooltip
                                       : control_to_tooltip(vm.hovered_control);
  const float tip_alpha = clamp01(vm.tooltip_opacity);
  const bool drawing_tooltip = (active_tip != TooltipTarget::None && tip_alpha > 0.01f &&
                                vm.active_drag_control == ControlId::None &&
                                !vm.capturing_ptt_key && !vm.capturing_mute_key);

  const int dyn_y0 = std::max(0, static_cast<int>(std::floor(sx(86.0f))));
  const int dyn_y1 = std::min(surface.height, static_cast<int>(std::ceil(sx(224.0f))));
  const bool partial_blit_ok = !need_rebuild_chrome && !impl_->last_surface_had_tooltip &&
                               !drawing_tooltip && (surface.bitmap == impl_->last_surface_bitmap) &&
                               (surface.pixels == impl_->last_surface_pixels) &&
                               (surface.width == impl_->last_surface_w) &&
                               (surface.height == impl_->last_surface_h);

  if (partial_blit_ok) {
    if (dyn_y1 > dyn_y0) {
      const size_t offset = static_cast<size_t>(dyn_y0) * static_cast<size_t>(surface.width);
      const size_t count =
          static_cast<size_t>(dyn_y1 - dyn_y0) * static_cast<size_t>(surface.width);
      std::memcpy(surface.pixels + offset, impl_->static_chrome.pixels + offset,
                  count * sizeof(uint32_t));
    }
  } else {
    const size_t total_px =
        static_cast<size_t>(surface.width) * static_cast<size_t>(surface.height);
    std::memcpy(surface.pixels, impl_->static_chrome.pixels, total_px * sizeof(uint32_t));
  }

  // --------------------------------------------------------------------------
  // DYNAMIC TELEMETRY BAND (y = 88..223 — redrawn cleanly at 30 fps)
  // --------------------------------------------------------------------------
  if (vm.click_rejected) {
    const RectF click_pill = srect(274.0f, 89.0f, 108.0f, 18.0f);
    draw_rounded_rect(surface, click_pill, sx(3.0f), rgb(0x2E, 0x22, 0x0B), kAccentAmber, sx(1.0f));
    draw_text_gdi(surface.dc, impl_->f_mono_tiny, kAccentAmber, click_pill, L"CLICK FILTERED",
                  DT_CENTER | DT_VCENTER, &surface);
  }

  {
    const int voice_pct =
        static_cast<int>(std::lround(std::clamp(vm.voice_confidence, 0.0f, 1.0f) * 100.0f));
    const bool voice_hot = voice_pct >= 55 && !vm.muted;
    const RectF voice_pill = srect(388.0f, 89.0f, 84.0f, 18.0f);
    draw_rounded_rect(surface, voice_pill, sx(3.0f),
                      voice_hot ? rgb(0x13, 0x26, 0x1B) : kRecessedBg,
                      voice_hot ? rgb(0x24, 0x6A, 0x41) : kBorderSubtle, sx(1.0f));
    wchar_t vbuf[24]{};
    std::swprintf(vbuf, 24, L"VOICE %d%%", voice_pct);
    draw_text_gdi(surface.dc, impl_->f_mono_tiny, voice_hot ? kAccentLive : kInkSecondary,
                  voice_pill, vbuf, DT_CENTER | DT_VCENTER, &surface);
  }

  {
    const RectF noise_pill = srect(478.0f, 89.0f, 96.0f, 18.0f);
    draw_rounded_rect(surface, noise_pill, sx(3.0f), kRecessedBg, kBorderSubtle, sx(1.0f));
    wchar_t nbuf[32]{};
    std::swprintf(nbuf, 32, L"NOISE %.0f dB", std::clamp(vm.noise_floor_db, -96.0f, 0.0f));
    draw_text_gdi(surface.dc, impl_->f_mono_tiny, kInkSecondary, noise_pill, nbuf,
                  DT_CENTER | DT_VCENTER, &surface);
  }

  {
    const Color db_color = vm.muted ? kAccentMuted
                           : vm.transmitting
                               ? kAccentTx
                               : (vm.voice_confidence >= 0.55f ? kAccentLive : kInkPrimary);
    const RectF db_rect = srect(578.0f, 88.0f, 74.0f, 20.0f);
    draw_text_gdi(surface.dc, impl_->f_mono_bold, db_color, db_rect, format_db(vm.current_db, 1),
                  DT_RIGHT | DT_VCENTER, &surface);
  }

  // Noise floor dashed baseline.
  if (vm.noise_floor_db > -60.0f && vm.noise_floor_db < 0.0f) {
    const float ny = db_to_plot_y(vm.noise_floor_db);
    draw_hline(surface, plot.x, plot.x + plot.w, ny, rgb(0x36, 0x36, 0x32), true, sx(3.0f),
               sx(5.0f));
  }

  // Close & Open threshold guide lines inside scope.
  const float close_y = db_to_plot_y(vm.config.close_threshold_db);
  const float open_y = db_to_plot_y(vm.config.open_threshold_db);
  draw_hline(surface, plot.x, plot.x + plot.w, close_y,
             is_hot(ControlId::CloseThresholdSlider) ? kAccentLive : rgb(0x22, 0x7A, 0x48), true,
             sx(5.0f), sx(4.0f));
  draw_hline(surface, plot.x, plot.x + plot.w, open_y,
             is_hot(ControlId::OpenThresholdSlider) ? kAccentTx : rgb(0xB8, 0x4A, 0x0C), false);

  // Waveform trace + soft area fill underneath.
  const Color trace_col = vm.muted ? kAccentMuted
                          : vm.transmitting
                              ? kAccentTx
                              : (vm.voice_confidence >= 0.55f ? kAccentLive : kTraceIdle);
  const Color fill_col = rgb(trace_col.r, trace_col.g, trace_col.b, 34);

  constexpr size_t kN = SharedTelemetry::kWaveformSize;
  const uint32_t start_idx = vm.waveform_write_idx % static_cast<uint32_t>(kN);
  std::array<float, kN> sample_x{};
  std::array<float, kN> sample_y{};
  for (size_t i = 0; i < kN; ++i) {
    const size_t ring_i = (start_idx + i) % kN;
    const float db = std::clamp(vm.waveform_db[ring_i], -60.0f, 0.0f);
    sample_x[i] = plot.x + (static_cast<float>(i) / static_cast<float>(kN - 1)) * plot.w;
    sample_y[i] = db_to_plot_y(db);
  }

  const int plot_x0 = std::max(0, static_cast<int>(std::ceil(plot.x)));
  const int plot_x1 = std::min(surface.width, static_cast<int>(std::floor(plot.x + plot.w)));
  const int plot_y0 = std::max(0, static_cast<int>(std::ceil(plot.y)));
  const int plot_y1 = std::min(surface.height, static_cast<int>(std::floor(plot.y + plot.h)));
  const float inv_plot_w = (plot.w > 1e-4f) ? (1.0f / plot.w) : 0.0f;
  const float inv_plot_h = 1.0f / std::max(1.0f, plot.h);
  const size_t stride = static_cast<size_t>(surface.width);
  const uint32_t fill_r = fill_col.r;
  const uint32_t fill_g = fill_col.g;
  const uint32_t fill_b = fill_col.b;
  const float max_a256 = (static_cast<float>(fill_col.a) / 255.0f) * 0.85f * 256.0f;
  const int32_t step_a_fp =
      std::max<int32_t>(1, static_cast<int32_t>(max_a256 * inv_plot_h * 65536.0f + 0.5f));
  for (int px = plot_x0; px < plot_x1; ++px) {
    const float fx = static_cast<float>(px) + 0.5f;
    const float t_idx = clamp01((fx - plot.x) * inv_plot_w) * static_cast<float>(kN - 1);
    const size_t i0 = static_cast<size_t>(t_idx);
    const size_t i1 = std::min(i0 + 1, kN - 1);
    const float frac = t_idx - static_cast<float>(i0);
    const float wy = sample_y[i0] + (sample_y[i1] - sample_y[i0]) * frac;
    const int wy_i = std::max(plot_y0, static_cast<int>(std::ceil(wy)));
    if (wy_i >= plot_y1) continue;
    const float start_depth = 1.0f - clamp01((static_cast<float>(wy_i) - wy) * inv_plot_h);
    int32_t a_fp = static_cast<int32_t>(start_depth * max_a256 * 65536.0f + 32768.0f);
    uint32_t* dst_px =
        surface.pixels + static_cast<size_t>(wy_i) * stride + static_cast<size_t>(px);
    for (int py = wy_i; py < plot_y1; ++py, dst_px += stride, a_fp -= step_a_fp) {
      if (a_fp < 65536) break;
      const uint32_t a256 = static_cast<uint32_t>(a_fp >> 16);
      const uint32_t inv = 256u - a256;
      const uint32_t dst = *dst_px;
      const uint32_t out_r = (fill_r * a256 + ((dst >> 16) & 0xFFu) * inv + 128u) >> 8;
      const uint32_t out_g = (fill_g * a256 + ((dst >> 8) & 0xFFu) * inv + 128u) >> 8;
      const uint32_t out_b = (fill_b * a256 + (dst & 0xFFu) * inv + 128u) >> 8;
      *dst_px = 0xFF000000u | (out_r << 16) | (out_g << 8) | out_b;
    }
  }

  const float half_thick = std::max(0.75f, 0.85f * dpi);
  for (size_t i = 0; i + 1 < kN; ++i) {
    draw_segment_aa(surface, sample_x[i], sample_y[i], sample_x[i + 1], sample_y[i + 1], half_thick,
                    trace_col, plot);
  }

  draw_rect_solid(surface, plot.x + plot.w - sx(4.0f), close_y - sx(2.0f), sx(4.0f), sx(4.0f),
                  kAccentLive);
  draw_rect_solid(surface, plot.x + plot.w - sx(4.0f), open_y - sx(2.0f), sx(4.0f), sx(4.0f),
                  kAccentTx);

  // Live horizontal peak meter fill & PK readout.
  {
    const float fill_x = db_to_meter_x(vm.current_db);
    const float fill_w = std::max(0.0f, fill_x - (meter_rect.x + sx(1.0f)));
    if (fill_w > 0.5f) {
      const Color bar_col = vm.muted          ? kAccentMuted
                            : vm.transmitting ? kAccentTx
                                              : (vm.current_db >= vm.config.close_threshold_db
                                                     ? kAccentLive
                                                     : rgb(0x52, 0x52, 0x4E));
      draw_rounded_rect(surface,
                        {meter_rect.x + sx(1.0f), meter_rect.y + sx(1.0f),
                         std::min(fill_w, meter_rect.w - sx(2.0f)), meter_rect.h - sx(2.0f)},
                        sx(2.0f), bar_col, rgb(0, 0, 0, 0), 0.0f);
    }
    if (vm.peak_db > -59.5f) {
      const float pk_x = db_to_meter_x(vm.peak_db);
      draw_rect_solid(surface, pk_x - sx(1.0f), meter_rect.y + sx(1.0f), sx(2.0f),
                      meter_rect.h - sx(2.0f), kInkPrimary);
    }
    draw_rect_solid(surface, db_to_meter_x(vm.config.close_threshold_db) - sx(0.75f), meter_rect.y,
                    sx(1.5f), meter_rect.h, kAccentLive);
    draw_rect_solid(surface, db_to_meter_x(vm.config.open_threshold_db) - sx(0.75f), meter_rect.y,
                    sx(1.5f), meter_rect.h, kAccentTx);
  }
  {
    wchar_t pkbuf[24]{};
    std::swprintf(pkbuf, 24, L"PK %.0f dB", std::clamp(vm.peak_db, -96.0f, 0.0f));
    draw_text_gdi(surface.dc, impl_->f_mono_tiny, kInkDim, srect(422.0f, 210.0f, 68.0f, 12.0f),
                  pkbuf, DT_RIGHT | DT_VCENTER, &surface);
  }

  // --------------------------------------------------------------------------
  // 7. FLOATING HARDWARE TOOLTIP POPOVER (Glyph-Ink Optical Centering + Fade)
  // --------------------------------------------------------------------------
  if (drawing_tooltip) {
    const TooltipCopy copy = tooltip_copy_for(active_tip);
    RectF anchor{};
    bool found_anchor = false;
    for (const auto& tr : impl_->cached_tooltip_regions) {
      if (tr.target == active_tip) {
        anchor = tr.bounds;
        found_anchor = true;
        break;
      }
    }

    if (found_anchor && copy.title != nullptr && copy.title[0] != L'\0' && copy.body != nullptr &&
        copy.body[0] != L'\0') {
      const int tip_dpi_milli = static_cast<int>(std::lround(dpi * 1000.0f));
      const float radius = sx(5.0f);
      const float border_w = std::max(1.0f, sx(1.0f));

      int card_w = 0;
      int card_h = 0;
      bool card_ready = false;

      const bool tip_cache_hit = (impl_->cached_tip_target == active_tip) &&
                                 (impl_->cached_tip_dpi_milli == tip_dpi_milli) &&
                                 (impl_->cached_tip_card_w > 0) && (impl_->cached_tip_card_h > 0) &&
                                 impl_->tooltip_card_scratch.valid() &&
                                 (impl_->tooltip_card_scratch.width == impl_->cached_tip_card_w) &&
                                 (impl_->tooltip_card_scratch.height == impl_->cached_tip_card_h);

      if (tip_cache_hit) {
        card_w = impl_->cached_tip_card_w;
        card_h = impl_->cached_tip_card_h;
        card_ready = true;
      } else {
        const int max_text_w = std::max(100, static_cast<int>(std::lround(sx(288.0f))));
        const int title_gap = std::max(3, static_cast<int>(std::lround(sx(4.0f))));
        const int pad_x = std::max(8, static_cast<int>(std::lround(sx(13.0f))));
        const int pad_y = std::max(6, static_cast<int>(std::lround(sx(10.0f))));

        // Measure title and wrapped body via GDI.
        RECT title_rc{0, 0, max_text_w, 0};
        {
          HGDIOBJ prev = SelectObject(surface.dc, impl_->f_micro.handle);
          DrawTextW(surface.dc, copy.title, -1, &title_rc,
                    DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
          SelectObject(surface.dc, prev);
        }
        RECT body_rc{0, 0, max_text_w, 0};
        {
          HGDIOBJ prev = SelectObject(surface.dc, impl_->f_label.handle);
          DrawTextW(surface.dc, copy.body, -1, &body_rc,
                    DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
          SelectObject(surface.dc, prev);
        }

        const int layout_w = std::max<int>(title_rc.right, body_rc.right);
        const int title_h = std::max<int>(1, title_rc.bottom);
        const int body_h = std::max<int>(1, body_rc.bottom);
        const int scratch_margin = 6;
        const int scratch_w = std::max(32, layout_w + scratch_margin * 2 + 8);
        const int scratch_h = std::max(32, title_h + title_gap + body_h + scratch_margin * 2 + 8);

        // Render white-on-black text to measure real glyph ink bounds (zero hardcoded +dy drift).
        int ink_min_x = scratch_margin;
        int ink_max_x = scratch_margin + std::max(1, layout_w) - 1;
        int ink_min_y = scratch_margin;
        int ink_max_y = scratch_margin + title_h + title_gap + body_h - 1;

        if (impl_->tooltip_text_scratch.create(scratch_w, scratch_h)) {
          std::memset(
              impl_->tooltip_text_scratch.pixels, 0,
              static_cast<size_t>(scratch_w) * static_cast<size_t>(scratch_h) * sizeof(uint32_t));
          SetBkMode(impl_->tooltip_text_scratch.dc, TRANSPARENT);
          SetTextColor(impl_->tooltip_text_scratch.dc, RGB(0xFF, 0xFF, 0xFF));

          {
            HGDIOBJ prev = SelectObject(impl_->tooltip_text_scratch.dc, impl_->f_micro.handle);
            RECT tr{scratch_margin, scratch_margin, scratch_w - scratch_margin,
                    scratch_margin + title_h + 4};
            DrawTextW(impl_->tooltip_text_scratch.dc, copy.title, -1, &tr,
                      DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(impl_->tooltip_text_scratch.dc, prev);
          }
          {
            HGDIOBJ prev = SelectObject(impl_->tooltip_text_scratch.dc, impl_->f_label.handle);
            RECT br{scratch_margin, scratch_margin + title_h + title_gap,
                    scratch_margin + max_text_w, scratch_h - 2};
            DrawTextW(impl_->tooltip_text_scratch.dc, copy.body, -1, &br,
                      DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
            SelectObject(impl_->tooltip_text_scratch.dc, prev);
          }

          int found_min_x = scratch_w;
          int found_max_x = -1;
          int found_min_y = scratch_h;
          int found_max_y = -1;
          for (int py = 0; py < scratch_h; ++py) {
            const uint32_t* row =
                impl_->tooltip_text_scratch.pixels + static_cast<size_t>(py) * scratch_w;
            for (int px = 0; px < scratch_w; ++px) {
              if ((row[px] & 0x00FFFFFFu) != 0u) {
                found_min_x = std::min(found_min_x, px);
                found_max_x = std::max(found_max_x, px);
                found_min_y = std::min(found_min_y, py);
                found_max_y = std::max(found_max_y, py);
              }
            }
          }
          if (found_max_x >= found_min_x && found_max_y >= found_min_y) {
            ink_min_x = found_min_x;
            ink_max_x = found_max_x;
            ink_min_y = found_min_y;
            ink_max_y = found_max_y;
          }
        }

        card_w = (ink_max_x - ink_min_x + 1) + 2 * pad_x;
        card_h = (ink_max_y - ink_min_y + 1) + 2 * pad_y;

        if (impl_->tooltip_card_scratch.create(card_w, card_h)) {
          fill_solid_opaque(impl_->tooltip_card_scratch, kTooltipBg);
          draw_rounded_rect(impl_->tooltip_card_scratch,
                            {0.0f, 0.0f, static_cast<float>(card_w), static_cast<float>(card_h)},
                            radius, kTooltipBg, kTooltipBorder, border_w);

          const int dx = pad_x - ink_min_x;
          const int dy = pad_y - ink_min_y;
          SetBkMode(impl_->tooltip_card_scratch.dc, TRANSPARENT);
          {
            HGDIOBJ prev = SelectObject(impl_->tooltip_card_scratch.dc, impl_->f_micro.handle);
            SetTextColor(impl_->tooltip_card_scratch.dc, to_colorref(kInkPrimary));
            RECT tr{scratch_margin + dx, scratch_margin + dy, card_w - 2,
                    scratch_margin + dy + title_h + 4};
            DrawTextW(impl_->tooltip_card_scratch.dc, copy.title, -1, &tr,
                      DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(impl_->tooltip_card_scratch.dc, prev);
          }
          {
            HGDIOBJ prev = SelectObject(impl_->tooltip_card_scratch.dc, impl_->f_label.handle);
            SetTextColor(impl_->tooltip_card_scratch.dc, to_colorref(kTooltipBodyInk));
            RECT br{scratch_margin + dx, scratch_margin + dy + title_h + title_gap,
                    scratch_margin + dx + max_text_w, card_h - 1};
            DrawTextW(impl_->tooltip_card_scratch.dc, copy.body, -1, &br,
                      DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
            SelectObject(impl_->tooltip_card_scratch.dc, prev);
          }
          impl_->cached_tip_target = active_tip;
          impl_->cached_tip_dpi_milli = tip_dpi_milli;
          impl_->cached_tip_card_w = card_w;
          impl_->cached_tip_card_h = card_h;
          card_ready = true;
        } else {
          impl_->cached_tip_target = TooltipTarget::None;
          impl_->cached_tip_dpi_milli = 0;
          impl_->cached_tip_card_w = 0;
          impl_->cached_tip_card_h = 0;
        }
      }

      if (card_ready) {
        // Smart placement: prefer above anchor, flip below near top edge, clamp horizontally.
        const float gap = sx(8.0f);
        const float edge_x = sx(12.0f);
        const float edge_y = sx(8.0f);
        bool place_above = true;
        float tip_y = std::round(anchor.y - static_cast<float>(card_h) - gap);
        if (tip_y < edge_y) {
          place_above = false;
          tip_y = std::round(anchor.y + anchor.h + gap);
        }
        const float max_tip_y =
            std::max(edge_y, static_cast<float>(surface.height) - edge_y - card_h);
        tip_y = std::clamp(tip_y, edge_y, max_tip_y);

        const float anchor_cx = anchor.x + anchor.w * 0.5f;
        const float max_tip_x =
            std::max(edge_x, static_cast<float>(surface.width) - edge_x - card_w);
        const float tip_x = std::clamp(std::round(anchor_cx - static_cast<float>(card_w) * 0.5f),
                                       edge_x, max_tip_x);

        // Soft SDF drop shadow behind tooltip popover.
        {
          const float sh_off_y = sx(3.0f);
          const float spread = sx(7.0f);
          const float cx = tip_x + static_cast<float>(card_w) * 0.5f;
          const float cy = tip_y + sh_off_y + static_cast<float>(card_h) * 0.5f;
          const float hx = static_cast<float>(card_w) * 0.5f;
          const float hy = static_cast<float>(card_h) * 0.5f;

          const int sx0 = std::max(0, static_cast<int>(std::floor(tip_x - spread)));
          const int sy0 = std::max(0, static_cast<int>(std::floor(tip_y + sh_off_y - spread)));
          const int sx1 =
              std::min(surface.width, static_cast<int>(std::ceil(tip_x + card_w + spread)));
          const int sy1 = std::min(surface.height,
                                   static_cast<int>(std::ceil(tip_y + sh_off_y + card_h + spread)));
          for (int py = sy0; py < sy1; ++py) {
            uint32_t* row = surface.pixels + static_cast<size_t>(py) * surface.width;
            const float fy = static_cast<float>(py) + 0.5f;
            for (int px = sx0; px < sx1; ++px) {
              const float fx = static_cast<float>(px) + 0.5f;
              const float d = sdf_rounded_box(fx, fy, cx, cy, hx, hy, radius);
              if (d < spread) {
                const float falloff = clamp01(1.0f - std::max(d, 0.0f) / spread);
                blend_pixel_opaque(row[px], rgb(0, 0, 0), falloff * falloff * 0.50f * tip_alpha);
              }
            }
          }
        }

        // Composite rounded tooltip card onto studio surface with opacity fade.
        {
          const int ix = static_cast<int>(std::lround(tip_x));
          const int iy = static_cast<int>(std::lround(tip_y));
          const float cx = static_cast<float>(card_w) * 0.5f;
          const float cy = static_cast<float>(card_h) * 0.5f;
          const float hx = cx;
          const float hy = cy;

          for (int ly = 0; ly < card_h; ++ly) {
            const int dy_px = iy + ly;
            if (dy_px < 0 || dy_px >= surface.height) continue;
            uint32_t* dst_row = surface.pixels + static_cast<size_t>(dy_px) * surface.width;
            const uint32_t* src_row =
                impl_->tooltip_card_scratch.pixels + static_cast<size_t>(ly) * card_w;
            const float fy = static_cast<float>(ly) + 0.5f;
            for (int lx = 0; lx < card_w; ++lx) {
              const int dx_px = ix + lx;
              if (dx_px < 0 || dx_px >= surface.width) continue;
              const float fx = static_cast<float>(lx) + 0.5f;
              const float d = sdf_rounded_box(fx, fy, cx, cy, hx, hy, radius);
              const float cov = clamp01(0.5f - d) * tip_alpha;
              if (cov <= 0.0f) continue;
              const uint32_t spx = src_row[lx];
              const Color sc =
                  rgb(static_cast<uint8_t>((spx >> 16) & 0xFFu),
                      static_cast<uint8_t>((spx >> 8) & 0xFFu), static_cast<uint8_t>(spx & 0xFFu));
              blend_pixel_opaque(dst_row[dx_px], sc, cov);
            }
          }
        }

        // Crisp anti-aliased pointer caret seamlessly merged with the card border.
        {
          const float caret_h = sx(5.0f);
          const float caret_hw = sx(5.5f);
          const float caret_cx = std::clamp(anchor_cx, tip_x + sx(14.0f),
                                            tip_x + static_cast<float>(card_w) - sx(14.0f));
          const float base_y =
              place_above ? (tip_y + static_cast<float>(card_h) - border_w) : (tip_y + border_w);
          const int y0 =
              std::max(0, static_cast<int>(std::floor(place_above ? (base_y - 0.5f)
                                                                  : (base_y - caret_h - 1.5f))));
          const int y1 = std::min(surface.height,
                                  static_cast<int>(std::ceil(place_above ? (base_y + caret_h + 1.5f)
                                                                         : (base_y + 0.5f))));
          const int x0 = std::max(0, static_cast<int>(std::floor(caret_cx - caret_hw - 1.5f)));
          const int x1 =
              std::min(surface.width, static_cast<int>(std::ceil(caret_cx + caret_hw + 1.5f)));

          for (int py = y0; py < y1; ++py) {
            uint32_t* row = surface.pixels + static_cast<size_t>(py) * surface.width;
            const float fy = static_cast<float>(py) + 0.5f;
            const float dist_from_base = place_above ? (fy - base_y) : (base_y - fy);
            if (dist_from_base < -0.5f || dist_from_base > caret_h + 1.0f) continue;

            const float t = clamp01(dist_from_base / caret_h);
            const float half_span = caret_hw * (1.0f - t);
            const float edge_slope = std::sqrt(caret_hw * caret_hw + caret_h * caret_h) / caret_h;
            const float border_span = border_w * edge_slope;

            for (int px = x0; px < x1; ++px) {
              const float fx = static_cast<float>(px) + 0.5f;
              const float adx = std::fabs(fx - caret_cx);
              const float d_outer = (adx - half_span) / edge_slope;
              const float d_tip = dist_from_base - caret_h;
              const float d = std::max(d_outer, d_tip);
              if (d > 1.0f) continue;

              const float outer_cov = clamp01(0.5f - d);
              if (outer_cov <= 0.0f) continue;

              const float inner_cov = clamp01(0.5f - (d_outer + border_w));
              if (dist_from_base < border_w && adx < half_span - border_span * 0.5f) {
                blend_pixel_opaque(row[px], kTooltipBg, outer_cov * tip_alpha);
              } else {
                if (inner_cov > 0.0f) {
                  blend_pixel_opaque(row[px], kTooltipBg, inner_cov * tip_alpha);
                }
                const float bd_cov = clamp01(outer_cov - inner_cov);
                if (bd_cov > 0.0f) {
                  blend_pixel_opaque(row[px], kTooltipBorder, bd_cov * tip_alpha);
                }
              }
            }
          }
        }
      }
    }
  }

  if (out_regions != nullptr) {
    *out_regions = impl_->cached_hit_regions;
  }
  if (out_tooltips != nullptr) {
    *out_tooltips = impl_->cached_tooltip_regions;
  }

  impl_->last_surface_bitmap = surface.bitmap;
  impl_->last_surface_pixels = surface.pixels;
  impl_->last_surface_w = surface.width;
  impl_->last_surface_h = surface.height;
  impl_->last_surface_had_tooltip = drawing_tooltip;
}

// ============================================================================
// HUD Pill Renderer (Premultiplied ARGB for UpdateLayeredWindow + Crisp PNG)
// ============================================================================

void UiRenderer::render_hud_pill(DibSurface& surface, bool muted, bool transmitting,
                                 float dpi_scale) {
  if (!surface.valid()) return;

  const float dpi = std::clamp(dpi_scale, 0.75f, 4.0f);
  impl_->ensure_fonts(dpi);

  const int w = surface.width;
  const int h = surface.height;
  std::memset(surface.pixels, 0,
              static_cast<size_t>(w) * static_cast<size_t>(h) * sizeof(uint32_t));

  const float margin = std::max(1.5f, 2.0f * dpi);
  const float pw = std::max(4.0f, static_cast<float>(w) - margin * 2.0f);
  const float ph = std::max(4.0f, static_cast<float>(h) - margin * 2.0f);
  const float cx = static_cast<float>(w) * 0.5f;
  const float cy = static_cast<float>(h) * 0.5f;
  const float hx = pw * 0.5f;
  const float hy = ph * 0.5f;
  const float radius = hy;  // Full capsule pill
  const float border_w = std::max(1.0f, 1.15f * dpi);

  Color fill_col = rgb(0x13, 0x13, 0x12);
  Color border_col = rgb(0x3D, 0x3D, 0x39);
  Color dot_col = kAccentLive;
  Color text_col = kInkPrimary;
  std::wstring label = L"MIC READY";

  if (muted) {
    fill_col = rgb(0x1E, 0x10, 0x12);
    border_col = kAccentMuted;
    dot_col = kAccentMuted;
    text_col = kInkPrimary;
    label = L"MIC MUTED";
  } else if (transmitting) {
    fill_col = rgb(0x20, 0x14, 0x0C);
    border_col = kAccentTx;
    dot_col = kAccentTx;
    text_col = kInkPrimary;
    label = L"ON AIR";
  }

  constexpr float kInteriorAlpha = 230.0f / 255.0f;  // 0xE6
  constexpr float kBorderAlpha = 246.0f / 255.0f;    // crisp outer hairline

  // Step 1: Anti-aliased capsule pill background & border in premultiplied BGRA.
  for (int py = 0; py < h; ++py) {
    uint32_t* row = surface.pixels + static_cast<size_t>(py) * static_cast<size_t>(w);
    const float fy = static_cast<float>(py) + 0.5f;
    for (int px = 0; px < w; ++px) {
      const float fx = static_cast<float>(px) + 0.5f;
      const float d = sdf_rounded_box(fx, fy, cx, cy, hx, hy, radius);
      if (d >= 1.0f) continue;

      const float outer_cov = clamp01(0.5f - d);
      if (outer_cov <= 0.0f) continue;

      const float inner_cov = clamp01(0.5f - (d + border_w));
      const float border_cov = clamp01(outer_cov - inner_cov);

      if (inner_cov > 0.0f) {
        blend_pixel_premul(row[px], fill_col, inner_cov * kInteriorAlpha);
      }
      if (border_cov > 0.0f) {
        blend_pixel_premul(row[px], border_col, border_cov * kBorderAlpha);
      }
    }
  }

  // Step 2: Crisp anti-aliased LED status dot (alpha = 0xFF at center + soft glow).
  const float dot_x = margin + ph * 0.48f;
  const float dot_y = cy;
  const float dot_r = std::max(3.5f, 4.4f * dpi);
  const float glow_r = dot_r * 2.2f;
  {
    const int gx0 = std::max(0, static_cast<int>(std::floor(dot_x - glow_r - 1.0f)));
    const int gy0 = std::max(0, static_cast<int>(std::floor(dot_y - glow_r - 1.0f)));
    const int gx1 = std::min(w, static_cast<int>(std::ceil(dot_x + glow_r + 1.0f)));
    const int gy1 = std::min(h, static_cast<int>(std::ceil(dot_y + glow_r + 1.0f)));
    for (int py = gy0; py < gy1; ++py) {
      uint32_t* row = surface.pixels + static_cast<size_t>(py) * static_cast<size_t>(w);
      const float dy = static_cast<float>(py) + 0.5f - dot_y;
      for (int px = gx0; px < gx1; ++px) {
        const float dx = static_cast<float>(px) + 0.5f - dot_x;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (dist < glow_r) {
          const float gt = 1.0f - dist / glow_r;
          blend_pixel_premul(row[px], dot_col, gt * gt * 0.36f);
        }
        const float cd = dist - dot_r;
        if (cd < 1.0f) {
          blend_pixel_premul(row[px], dot_col, clamp01(0.5f - cd));
        }
      }
    }
  }

  // Step 3: Render crisp text via grayscale anti-aliased scratch coverage -> optical ink centering.
  if (impl_->hud_scratch.create(w, h) && impl_->f_hud_aa != nullptr) {
    std::memset(impl_->hud_scratch.pixels, 0,
                static_cast<size_t>(w) * static_cast<size_t>(h) * sizeof(uint32_t));
    const float text_x0 = dot_x + dot_r + 8.0f * dpi;
    const float text_x1 = static_cast<float>(w) - margin - 10.0f * dpi;
    if (text_x1 > text_x0 + 4.0f) {
      HGDIOBJ prev = SelectObject(impl_->hud_scratch.dc, impl_->f_hud_aa);
      SetBkMode(impl_->hud_scratch.dc, TRANSPARENT);
      SetTextColor(impl_->hud_scratch.dc, RGB(0xFF, 0xFF, 0xFF));
      RECT tr{0, 0, w, h};
      DrawTextW(impl_->hud_scratch.dc, label.c_str(), static_cast<int>(label.size()), &tr,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      SelectObject(impl_->hud_scratch.dc, prev);

      int ink_min_x = w;
      int ink_max_x = -1;
      int ink_min_y = h;
      int ink_max_y = -1;
      for (int py = 0; py < h; ++py) {
        const uint32_t* row =
            impl_->hud_scratch.pixels + static_cast<size_t>(py) * static_cast<size_t>(w);
        for (int px = 0; px < w; ++px) {
          if (((row[px] >> 8) & 0xFFu) > 0u) {
            ink_min_x = std::min(ink_min_x, px);
            ink_max_x = std::max(ink_max_x, px);
            ink_min_y = std::min(ink_min_y, py);
            ink_max_y = std::max(ink_max_y, py);
          }
        }
      }

      if (ink_max_x >= ink_min_x && ink_max_y >= ink_min_y) {
        const float target_cx = 0.5f * (text_x0 + text_x1);
        const float target_cy = 0.5f * (margin + (static_cast<float>(h) - margin));
        const float ink_cx = 0.5f * static_cast<float>(ink_min_x + ink_max_x) + 0.5f;
        const float ink_cy = 0.5f * static_cast<float>(ink_min_y + ink_max_y) + 0.5f;
        const int dx = static_cast<int>(std::lround(target_cx - ink_cx));
        const int dy = static_cast<int>(std::lround(target_cy - ink_cy));

        for (int py = ink_min_y; py <= ink_max_y; ++py) {
          const int dst_y = py + dy;
          if (dst_y < 0 || dst_y >= h) continue;
          const uint32_t* src_row =
              impl_->hud_scratch.pixels + static_cast<size_t>(py) * static_cast<size_t>(w);
          uint32_t* dst_row = surface.pixels + static_cast<size_t>(dst_y) * static_cast<size_t>(w);
          for (int px = ink_min_x; px <= ink_max_x; ++px) {
            const uint8_t cov = static_cast<uint8_t>((src_row[px] >> 8) & 0xFFu);
            if (cov == 0u) continue;
            const int dst_x = px + dx;
            if (dst_x < 0 || dst_x >= w) continue;
            blend_pixel_premul(dst_row[dst_x], text_col, static_cast<float>(cov) / 255.0f);
          }
        }
      }
    }
  }
}

// ============================================================================
// Hit Testing
// ============================================================================

ControlId UiRenderer::hit_test(const std::vector<UiHitRegion>& regions, float x, float y) {
  for (auto it = regions.rbegin(); it != regions.rend(); ++it) {
    if (it->bounds.contains(x, y)) {
      return it->id;
    }
  }
  return ControlId::None;
}

TooltipTarget UiRenderer::hit_test_tooltip(const std::vector<UiTooltipRegion>& regions, float x,
                                           float y) {
  for (auto it = regions.rbegin(); it != regions.rend(); ++it) {
    if (it->bounds.contains(x, y)) {
      return it->target;
    }
  }
  return TooltipTarget::None;
}

// ============================================================================
// WIC PNG Export
// ============================================================================

bool UiRenderer::save_dib_to_png(const DibSurface& surface, const std::wstring& path) {
  if (!surface.valid() || path.empty()) {
    return false;
  }

  HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool need_uninit = SUCCEEDED(hr_co);
  if (hr_co == RPC_E_CHANGED_MODE) {
    hr_co = S_OK;
  }
  if (FAILED(hr_co)) {
    return false;
  }

  bool ok = false;
  {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;

    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(factory.put()));
    if (SUCCEEDED(hr)) {
      hr = factory->CreateStream(stream.put());
    }
    if (SUCCEEDED(hr)) {
      hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    }
    if (SUCCEEDED(hr)) {
      hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put());
    }
    if (SUCCEEDED(hr)) {
      hr = encoder->Initialize(stream.get(), WICBitmapEncoderNoCache);
    }
    if (SUCCEEDED(hr)) {
      hr = encoder->CreateNewFrame(frame.put(), nullptr);
    }
    if (SUCCEEDED(hr)) {
      hr = frame->Initialize(nullptr);
    }
    if (SUCCEEDED(hr)) {
      hr = frame->SetSize(static_cast<UINT>(surface.width), static_cast<UINT>(surface.height));
    }

    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(hr)) {
      hr = frame->SetPixelFormat(&format);
    }

    if (SUCCEEDED(hr)) {
      // Un-premultiply translucent pixels (0 < a < 255) for straight-alpha PNG accuracy.
      const size_t total = static_cast<size_t>(surface.width) * static_cast<size_t>(surface.height);
      std::vector<uint32_t> straight(total);
      for (size_t i = 0; i < total; ++i) {
        const uint32_t px = surface.pixels[i];
        const uint32_t a = (px >> 24) & 0xFFu;
        if (a == 0u || a == 255u) {
          straight[i] = px;
        } else {
          const uint32_t r = (px >> 16) & 0xFFu;
          const uint32_t g = (px >> 8) & 0xFFu;
          const uint32_t b = px & 0xFFu;
          const uint8_t ur = static_cast<uint8_t>(std::min(255u, (r * 255u + a / 2u) / a));
          const uint8_t ug = static_cast<uint8_t>(std::min(255u, (g * 255u + a / 2u) / a));
          const uint8_t ub = static_cast<uint8_t>(std::min(255u, (b * 255u + a / 2u) / a));
          straight[i] = pack_bgra(ur, ug, ub, static_cast<uint8_t>(a));
        }
      }

      const UINT stride = static_cast<UINT>(surface.width) * 4u;
      const UINT buf_size = stride * static_cast<UINT>(surface.height);
      hr = frame->WritePixels(static_cast<UINT>(surface.height), stride, buf_size,
                              reinterpret_cast<BYTE*>(straight.data()));
    }
    if (SUCCEEDED(hr)) {
      hr = frame->Commit();
    }
    if (SUCCEEDED(hr)) {
      hr = encoder->Commit();
    }
    ok = SUCCEEDED(hr);
  }

  if (need_uninit) {
    CoUninitialize();
  }
  return ok;
}

}  // namespace openmic
