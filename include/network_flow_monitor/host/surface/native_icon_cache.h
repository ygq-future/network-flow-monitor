#ifndef NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_ICON_CACHE_H
#define NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_ICON_CACHE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nfm::host::surface {

struct PremultipliedIconBitmap {
    std::uint32_t width{0};
    std::uint32_t height{0};
    std::vector<std::uint8_t> bgra_pixels;

    [[nodiscard]] bool valid() const noexcept {
        return width > 0U && height > 0U &&
               bgra_pixels.size() == (static_cast<std::size_t>(width) * height * 4U);
    }
};

class NativeIconCache {
  public:
    static constexpr std::size_t kMaxEntries = 64U;
    static constexpr std::uint32_t kIconSizePx = 32U;

    [[nodiscard]] static std::string normalize_key(std::string_view executable_path);
    [[nodiscard]] const PremultipliedIconBitmap* get_or_extract(std::string_view executable_path);
    void clear() noexcept;

    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }

  private:
    struct CacheEntry {
        PremultipliedIconBitmap bitmap;
        std::uint64_t last_used_seq{0};
    };

    void evict_if_full() noexcept;

    std::unordered_map<std::string, CacheEntry> entries_;
    std::uint64_t access_counter_{0};
};

} // namespace nfm::host::surface

#endif // NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_ICON_CACHE_H
