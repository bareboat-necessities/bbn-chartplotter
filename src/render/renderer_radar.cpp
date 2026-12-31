#include "render/renderer_impl.hpp"
#include <bit>

namespace chart {
namespace {
using namespace chart_api::chart;
using chart_api::chart::detail::RadarImage;

// A sparse interval belongs half to each neighbour, but only when the
// neighbours were consecutive captures in the same continuous scan.
float halfWidth(const RadarImage &image, unsigned slot, int direction) {
    const auto &a = *image.rows[slot];
    const auto n = image.source.slots;
    const auto limit = image.source.sparse ? std::min(16u, n / 256) : 1u;
    const auto unit = std::numbers::pi_v<float> / n;
    for (unsigned step = 1; step <= limit; ++step) {
        const auto &b = image.rows[(slot + n + direction * int(step)) % n];
        if (!b) continue;
        if (b->sequence == a.sequence + direction && a.rangeMeters == b->rangeMeters &&
            (!a.unixMillis || !b->unixMillis || std::abs(double(*a.unixMillis) - double(*b->unixMillis)) <= 100) &&
            std::chrono::abs(a.received - b->received) <= std::chrono::milliseconds(100))
            return step * unit;
        break;
    }
    return unit;
}

void updateRows(RadarBuffer &buffer, RadarImage &image) {
    const auto &s = image.source;
    auto words = reinterpret_cast<std::uint32_t *>(buffer.data.mapped);
    const auto brightness = image.style.palette == RadarPalette::day    ? 1.f
                            : image.style.palette == RadarPalette::dusk ? .72f
                                                                        : .45f;
    unsigned i = 0;
    for (const auto &c : s.legend) {
        words[i++] = unsigned(c.red * brightness) | (unsigned(c.green * brightness) << 8) |
                     (unsigned(c.blue * brightness) << 16) | (unsigned(c.alpha * image.style.opacity) << 24);
    }
    image.bytes += i * 4;
    for (i = 0; i < s.slots; ++i) {
        auto &serial = buffer.sequences[i];
        const auto &row = image.rows[i];
        auto dest = words + 256 + i * buffer.stride;
        if (!row) {
            if (serial) {
                dest[0] = 0;
                image.bytes += sizeof(*dest);
                serial = 0;
            }
            continue;
        }
        if (s.sparse || serial != row->sequence) {
            dest[1] = std::bit_cast<unsigned>(-halfWidth(image, i, -1));
            dest[2] = std::bit_cast<unsigned>(halfWidth(image, i, 1));
            image.bytes += 8;
        }
        if (serial == row->sequence) continue;
        serial = row->sequence;
        const GeoPoint origin{row->antenna->longitude, row->antenna->latitude};
        const auto bearing = 360.0 * i / s.slots;
        for (unsigned j = 0; j <= buffer.segments; ++j) {
            const auto geo = j ? geodesicDirect(origin, bearing, row->rangeMeters * j / buffer.segments) : origin;
            if (std::abs(geo.latitude) > 85.05112878) {
                image.limited = true;
                serial = 0;
                break;
            }
            const auto p = nearestWorldCopy(toProjected(geo), buffer.anchor.x);
            dest[3 + 2 * j] = std::bit_cast<unsigned>(float(p.x - buffer.anchor.x));
            dest[4 + 2 * j] = std::bit_cast<unsigned>(float(p.y - buffer.anchor.y));
            image.bytes += 2 * sizeof(*dest);
        }
        dest[0] = serial ? static_cast<unsigned>(row->samples.size()) : 0;
        image.bytes += sizeof(*dest);
        if (!serial) continue;
        const auto offset = 5 + 2 * buffer.segments;
        std::memcpy(dest + offset, row->samples.data(), row->samples.size());
        image.bytes += row->samples.size();
        ++image.uploads;
    }
    buffer.instances = s.slots;
}
} // namespace

void Renderer::Impl::initRadar() {
    if (!radarDescriptors_) {
        VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                             VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        auto set = vkInfo<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        set.bindingCount = 1;
        set.pBindings = &binding;
        check(vkCreateDescriptorSetLayout(device_, &set, nullptr, &radarDescriptors_), "Radar descriptors");
    }
    if (!radarLayout_) {
        VkPushConstantRange transform{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(RadarTransform)};
        auto layout = vkInfo<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        layout.setLayoutCount = 1;
        layout.pSetLayouts = &radarDescriptors_;
        layout.pushConstantRangeCount = 1;
        layout.pPushConstantRanges = &transform;
        check(vkCreatePipelineLayout(device_, &layout, nullptr, &radarLayout_), "Radar layout");
    }
    if (!radarPool_) {
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, Radar::maxSources * framesInFlight};
        auto pool = vkInfo<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        pool.maxSets = size.descriptorCount;
        check(vkCreateDescriptorPool(device_, &pool, nullptr, &radarPool_), "Radar pool");
    }
    if (!radarPipeline_) createDrawPipeline(format_, DrawPass::radar, radarPipeline_);
}

void Renderer::Impl::prepareRadar(Frame &frame, std::span<RadarImage> images) {
    // Only the frame whose fence just signalled can be modified or freed.
    for (auto &b : frame.radar) b.instances = 0;
    for (unsigned i = 0; i < frame.radar.size(); ++i) {
        auto &b = frame.radar[i];
        if (i >= images.size()) {
            b.data.reset();
            b.sequences.clear();
            continue;
        }
        auto &image = images[i];
        image.limited = false;
        const auto &s = image.source;
        try {
            initRadar();
            if (!b.set) {
                auto alloc = vkInfo<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
                alloc.descriptorPool = radarPool_;
                alloc.descriptorSetCount = 1;
                alloc.pSetLayouts = &radarDescriptors_;
                check(vkAllocateDescriptorSets(device_, &alloc, &b.set), "Radar set");
            }
            if (!b.data.buffer || b.generation != s.generation || b.id != s.id) {
                const auto &first = **std::ranges::find_if(image.rows, [](auto &r) { return bool(r); });
                b.anchor = toProjected({first.antenna->longitude, first.antenna->latitude});
                const double step = 800 * projectedToGroundScale(b.anchor.y);
                b.segments = unsigned(std::clamp(std::ceil(first.rangeMeters / step), 1., 64.));
                b.stride = 5 + 2 * b.segments + (s.maxSamples + 3) / 4;
                const VkDeviceSize size = 4 * (256 + b.stride * s.slots);
                if (size > deviceProperties_.limits.maxStorageBufferRange) {
                    image.limited = true;
                    continue;
                }
                if (size > b.data.capacity) {
                    b.data.reset();
                    createBuffer(b.data, size, BufferPurpose::radar);
                    VkDescriptorBufferInfo info{b.data.buffer, 0, size};
                    auto write = vkInfo<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                    write.dstSet = b.set;
                    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    write.descriptorCount = 1;
                    write.pBufferInfo = &info;
                    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
                }
                b.id = s.id;
                b.generation = s.generation;
                b.sequences.assign(s.slots, 0);
                std::memset(b.data.mapped, 0, size);
            }
            updateRows(b, image);
        } catch (const GpuBudgetExceeded &) {
            image.limited = true;
        } catch (const std::runtime_error &) {
            image.limited = true;
        }
    }
}

unsigned Renderer::Impl::recordRadar(const Frame &frame, View view, int width, int height) const {
    const auto basis = viewBasis(view);
    const double dx = 2 / (view.metersPerPixel * width), dy = -2 / (view.metersPerPixel * height);
    unsigned draws{};
    for (const auto &b : frame.radar) {
        if (!b.instances) continue;
        const auto p = nearestWorldCopy(b.anchor, view.center.x);
        RadarTransform transform{float(p.x - view.center.x),
                                 float(p.y - view.center.y),
                                 float(dx * basis.horizontal.x),
                                 float(dx * basis.horizontal.y),
                                 float(dy * basis.vertical.x),
                                 float(dy * basis.vertical.y),
                                 b.stride,
                                 b.segments,
                                 (256u + b.instances - 1) / b.instances};
        vkCmdBindPipeline(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, radarPipeline_);
        vkCmdBindDescriptorSets(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, radarLayout_, 0, 1, &b.set, 0,
                                nullptr);
        vkCmdPushConstants(frame.commands, radarLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform),
                           &transform);
        vkCmdDraw(frame.commands, b.segments * 6 * transform.slices, b.instances, 0, 0);
        ++draws;
    }
    return draws;
}
} // namespace chart
