#include "meshtinker/image/image.hpp"

#include <algorithm>
#include <cstring>

namespace meshtinker::image {

namespace {

struct Level {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> pixels;
    std::vector<std::uint8_t> mask;
};

} // namespace

void fill(Image& image, std::vector<std::uint8_t>& mask) {
    std::vector<Level> levels;
    {
        Level base;
        base.width = image.width;
        base.height = image.height;
        base.pixels = std::move(image.pixels);
        base.mask = std::move(mask);
        levels.push_back(std::move(base));
    }
    while (levels.back().width > 1 || levels.back().height > 1) {
        const Level& fine = levels.back();
        Level coarse;
        coarse.width = std::max(1u, (fine.width + 1) / 2);
        coarse.height = std::max(1u, (fine.height + 1) / 2);
        coarse.pixels.assign(static_cast<std::size_t>(coarse.width) * coarse.height * 4, 0);
        coarse.mask.assign(static_cast<std::size_t>(coarse.width) * coarse.height, 0);
        for (std::uint32_t y = 0; y < coarse.height; ++y) {
            for (std::uint32_t x = 0; x < coarse.width; ++x) {
                std::uint32_t sum[4] = {0, 0, 0, 0};
                std::uint32_t count = 0;
                for (std::uint32_t j = 0; j < 2; ++j) {
                    for (std::uint32_t i = 0; i < 2; ++i) {
                        const std::uint32_t fx = 2 * x + i;
                        const std::uint32_t fy = 2 * y + j;
                        if (fx >= fine.width || fy >= fine.height) {
                            continue;
                        }
                        const std::size_t f = static_cast<std::size_t>(fy) * fine.width + fx;
                        if (fine.mask[f] == 0) {
                            continue;
                        }
                        for (std::size_t c = 0; c < 4; ++c) {
                            sum[c] += fine.pixels[f * 4 + c];
                        }
                        ++count;
                    }
                }
                if (count == 0) {
                    continue;
                }
                const std::size_t t = static_cast<std::size_t>(y) * coarse.width + x;
                coarse.mask[t] = 1;
                for (std::size_t c = 0; c < 4; ++c) {
                    coarse.pixels[t * 4 + c] = static_cast<std::uint8_t>((sum[c] + count / 2) / count);
                }
            }
        }
        levels.push_back(std::move(coarse));
    }
    for (std::size_t l = levels.size() - 1; l-- > 0;) {
        Level& fine = levels[l];
        const Level& coarse = levels[l + 1];
        for (std::uint32_t y = 0; y < fine.height; ++y) {
            for (std::uint32_t x = 0; x < fine.width; ++x) {
                const std::size_t f = static_cast<std::size_t>(y) * fine.width + x;
                if (fine.mask[f] != 0) {
                    continue;
                }
                const std::size_t c = static_cast<std::size_t>(y / 2) * coarse.width + x / 2;
                std::memcpy(&fine.pixels[f * 4], &coarse.pixels[c * 4], 4);
                fine.mask[f] = coarse.mask[c];
            }
        }
        levels.resize(l + 1);
    }
    image.pixels = std::move(levels.front().pixels);
}


} // namespace meshtinker::image
