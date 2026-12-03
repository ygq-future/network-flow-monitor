#include "network_flow_monitor/host/surface/native_icon_cache.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellapi.h>

namespace nfm::host::surface {
namespace {
struct ScopedIcon final {
    HICON handle{nullptr};
    explicit ScopedIcon(HICON h) noexcept : handle(h) {}
    ~ScopedIcon() {
        if (handle != nullptr) {
            DestroyIcon(handle);
        }
    }
    ScopedIcon(const ScopedIcon&) = delete;
    ScopedIcon& operator=(const ScopedIcon&) = delete;
    ScopedIcon(ScopedIcon&&) = delete;
    ScopedIcon& operator=(ScopedIcon&&) = delete;
};

struct ScopedScreenDc final {
    HDC handle{nullptr};
    explicit ScopedScreenDc(HDC h) noexcept : handle(h) {}
    ~ScopedScreenDc() {
        if (handle != nullptr) {
            ReleaseDC(nullptr, handle);
        }
    }
    ScopedScreenDc(const ScopedScreenDc&) = delete;
    ScopedScreenDc& operator=(const ScopedScreenDc&) = delete;
    ScopedScreenDc(ScopedScreenDc&&) = delete;
    ScopedScreenDc& operator=(ScopedScreenDc&&) = delete;
};

struct ScopedMemDc final {
    HDC handle{nullptr};
    explicit ScopedMemDc(HDC h) noexcept : handle(h) {}
    ~ScopedMemDc() {
        if (handle != nullptr) {
            DeleteDC(handle);
        }
    }
    ScopedMemDc(const ScopedMemDc&) = delete;
    ScopedMemDc& operator=(const ScopedMemDc&) = delete;
    ScopedMemDc(ScopedMemDc&&) = delete;
    ScopedMemDc& operator=(ScopedMemDc&&) = delete;
};

struct ScopedBitmap final {
    HBITMAP handle{nullptr};
    explicit ScopedBitmap(HBITMAP h) noexcept : handle(h) {}
    ~ScopedBitmap() {
        if (handle != nullptr) {
            DeleteObject(handle);
        }
    }
    ScopedBitmap(const ScopedBitmap&) = delete;
    ScopedBitmap& operator=(const ScopedBitmap&) = delete;
    ScopedBitmap(ScopedBitmap&&) = delete;
    ScopedBitmap& operator=(ScopedBitmap&&) = delete;
};

struct ScopedSelectObject final {
    HDC dc{nullptr};
    HGDIOBJ previous{nullptr};
    ScopedSelectObject(HDC target_dc, HGDIOBJ object) noexcept : dc(target_dc) {
        if (dc != nullptr && object != nullptr) {
            previous = SelectObject(dc, object);
        }
    }
    ~ScopedSelectObject() {
        if (dc != nullptr && previous != nullptr) {
            SelectObject(dc, previous);
        }
    }
    ScopedSelectObject(const ScopedSelectObject&) = delete;
    ScopedSelectObject& operator=(const ScopedSelectObject&) = delete;
    ScopedSelectObject(ScopedSelectObject&&) = delete;
    ScopedSelectObject& operator=(ScopedSelectObject&&) = delete;
};

[[nodiscard]] PremultipliedIconBitmap extract_icon_pixels(std::string_view utf8_path) {
    PremultipliedIconBitmap result{};
    if (utf8_path.empty()) {
        return result;
    }

    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_path.data(),
                                         static_cast<int>(utf8_path.size()), nullptr, 0);
    if (wlen <= 0) {
        return result;
    }
    std::wstring wpath(static_cast<std::size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_path.data(), static_cast<int>(utf8_path.size()),
                        wpath.data(), wlen);

    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(wpath.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       SHGFI_ICON | SHGFI_LARGEICON) == 0 ||
        sfi.hIcon == nullptr) {
        SHGetFileInfoW(wpath.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       SHGFI_ICON | SHGFI_SMALLICON);
    }
    if (sfi.hIcon == nullptr) {
        return result;
    }
    const ScopedIcon icon_guard(sfi.hIcon);

    constexpr int kSize = static_cast<int>(NativeIconCache::kIconSizePx);
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = kSize;
    bi.bV5Height = -kSize; // top-down for Direct2D ID2D1Bitmap
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    const ScopedScreenDc screen_dc(GetDC(nullptr));
    const ScopedMemDc mem_dc(CreateCompatibleDC(screen_dc.handle));
    void* bits = nullptr;
    const ScopedBitmap dib(CreateDIBSection(mem_dc.handle, reinterpret_cast<BITMAPINFO*>(&bi),
                                            DIB_RGB_COLORS, &bits, nullptr, 0));

    if (dib.handle != nullptr && bits != nullptr) {
        const ScopedSelectObject select_guard(mem_dc.handle, dib.handle);
        constexpr std::size_t kPixelBytes =
            static_cast<std::size_t>(kSize) * static_cast<std::size_t>(kSize) * 4U;
        std::memset(bits, 0, kPixelBytes);
        DrawIconEx(mem_dc.handle, 0, 0, icon_guard.handle, kSize, kSize, 0, nullptr, DI_NORMAL);
        GdiFlush();
        result.width = NativeIconCache::kIconSizePx;
        result.height = NativeIconCache::kIconSizePx;
        result.bgra_pixels.resize(kPixelBytes);
        std::memcpy(result.bgra_pixels.data(), bits, kPixelBytes);

        bool any_alpha = false;
        for (std::size_t idx = 3; idx < kPixelBytes; idx += 4) {
            if (result.bgra_pixels[idx] != 0U) {
                any_alpha = true;
                break;
            }
        }
        if (!any_alpha) {
            for (std::size_t idx = 0; idx < kPixelBytes; idx += 4) {
                if (result.bgra_pixels[idx] != 0U || result.bgra_pixels[idx + 1] != 0U ||
                    result.bgra_pixels[idx + 2] != 0U) {
                    result.bgra_pixels[idx + 3] = 255U;
                }
            }
        } else {
            // Premultiply RGB by alpha for D2D1_ALPHA_MODE_PREMULTIPLIED.
            for (std::size_t idx = 0; idx < kPixelBytes; idx += 4) {
                const std::uint32_t alpha = result.bgra_pixels[idx + 3];
                if (alpha < 255U) {
                    result.bgra_pixels[idx] = static_cast<std::uint8_t>(
                        ((result.bgra_pixels[idx] * alpha) + 127U) / 255U);
                    result.bgra_pixels[idx + 1] = static_cast<std::uint8_t>(
                        ((result.bgra_pixels[idx + 1] * alpha) + 127U) / 255U);
                    result.bgra_pixels[idx + 2] = static_cast<std::uint8_t>(
                        ((result.bgra_pixels[idx + 2] * alpha) + 127U) / 255U);
                }
            }
        }
    }
    return result;
}

} // namespace

std::string NativeIconCache::normalize_key(std::string_view executable_path) {
    std::string key;
    key.reserve(executable_path.size());
    for (const char ch : executable_path) {
        if (ch == '/') {
            key.push_back('\\');
        } else {
            key.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
    }
    return key;
}

const PremultipliedIconBitmap* NativeIconCache::get_or_extract(std::string_view executable_path) {
    if (executable_path.empty()) {
        return nullptr;
    }
    const std::string key = normalize_key(executable_path);
    auto it = entries_.find(key);
    if (it != entries_.end()) {
        it->second.last_used_seq = ++access_counter_;
        return it->second.bitmap.valid() ? &it->second.bitmap : nullptr;
    }

    evict_if_full();
    PremultipliedIconBitmap bitmap = extract_icon_pixels(executable_path);
    auto [inserted_it, _] = entries_.emplace(
        key, CacheEntry{.bitmap = std::move(bitmap), .last_used_seq = ++access_counter_});
    return inserted_it->second.bitmap.valid() ? &inserted_it->second.bitmap : nullptr;
}

void NativeIconCache::clear() noexcept {
    entries_.clear();
    access_counter_ = 0;
}

void NativeIconCache::evict_if_full() noexcept {
    if (entries_.size() < kMaxEntries) {
        return;
    }
    auto oldest = entries_.begin();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->second.last_used_seq < oldest->second.last_used_seq) {
            oldest = it;
        }
    }
    if (oldest != entries_.end()) {
        entries_.erase(oldest);
    }
}

} // namespace nfm::host::surface
