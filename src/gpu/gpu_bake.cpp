#include "gpu_bake.hpp"

#include "../detail.hpp"
#include "prepared.hpp"
#include "recorder.hpp"

#include <cstring>

namespace patina::gpu {

using namespace detail;

namespace {

constexpr double kGiveUpSeconds = 20;   // (a bake takes some hundredths)

struct MemorySizes {
    uint64_t device, upload, readback;
};
MemorySizes DryRun(Device& device, const PartInput& in, const Prepared& prepared) {
    Recording dry(device, nullptr);
    Recorder(dry, device, in, prepared).record(0);
    // (begin() was told of no uploads, so their copy in device memory, aligned, is still to be added)
    const uint64_t uploadCopy = device.uploadIsLocal ? 0 : dry.uploadSize + 256;
    return {dry.deviceSize + uploadCopy, dry.uploadSize, dry.readbackSize};
}

void MakePipelines(Device& device, const Prepared& prepared) {
    device.pipeline(prepared.look.code.data(), prepared.look.code.size());
    for (const Prepared::Generator& gen : prepared.generators)
        if (!gen.shader.code.empty())
            device.pipeline(gen.shader.code.data(), gen.shader.code.size());
}

Textures ReadTextures(const Recording& recording, const Outputs& out, const PartInput& in, const Prepared& prepared) {
    const uint32_t width = in.atlas.width, height = in.atlas.height;
    const auto image = [&](const Recording::Output& o, uint32_t w, uint32_t h) {
        const uint8_t* from = recording.read(o);
        return Image{w, h, std::vector<uint8_t>(from, from + o.size)};
    };
    FlagData flags;
    std::memcpy(&flags, recording.read(out.flags), sizeof flags);
    Textures t;
    t.albedo = image(out.albedo, width, height);
    t.pbr = image(out.rough, width, height);
    t.masks = image(out.mask, width, height);
    if (prepared.hasHeight)
        t.normal = image(out.normal, width, height);
    if (prepared.extra)
        t.filmOrGrowth = image(out.extra, width, height);
    if (flags.variant) {
        t.variantAlbedo = image(out.vAlbedo, width, height);
        t.variantPbr = image(out.vRough, width, height);
        if (prepared.hasHeight)
            t.variantNormal = image(out.vNormal, width, height);
        if (prepared.extra)
            t.variantFilmOrGrowth = image(out.vExtra, width, height);
    }
    if (in.look.transmission)
        SeparateTransmission(t, prepared.material.extra.what != Material::Impl::SecondLook::None);
    if (flags.placement && flags.placed8)
        t.placementMask = image(out.placement, out.halfWidth, out.halfHeight);
    if (out.height.size) {
        const auto heights = [&](const Recording::Output& o) {
            std::vector<float> to(o.size / 4);
            if (o.size)
                std::memcpy(to.data(), recording.read(o), o.size);
            return to;
        };
        const std::vector<float> own = heights(out.height), variant = heights(flags.variant ? out.vHeight : Recording::Output{});
        std::vector<uint8_t> valid(own.size());
        for (size_t i = 0; i < own.size(); ++i)
            valid[i] = own[i] < 1e29f;   // (material.comp's kNoHeight)
        KeepHeights(t, own, variant, valid, width, height);
    }
    return t;
}

} // namespace

Textures BakeOn(const std::shared_ptr<Device>& device, const PartInput& in) {
    StageTimer timer{in.name};
    if (!in.atlas.width || !in.atlas.height || in.mesh.indices.empty() || in.atlas.charts.empty())
        throw GpuError("nothing laid out");
    const Prepared prepared = Prepare(*device, in);
    const MemorySizes sizes = DryRun(*device, in, prepared);
    MakePipelines(*device, prepared);   // (before a slot is taken: a new material's are made while other parts bake)
    timer.lap("gpu:prepare");
    struct HeldSlot {
        Device& device;
        Slot& slot;
        ~HeldSlot() { device.give(slot); }
    } held{*device, device->take(sizes.device, sizes.upload, sizes.readback)};
    timer.lap("gpu:memory");
    Recording recording(*device, &held.slot);
    recording.setCharts(in.atlas);
    const Outputs out = Recorder(recording, *device, in, prepared).record(sizes.upload);
    timer.lap("gpu:record");
    device->submit(held.slot, kGiveUpSeconds);
    timer.lap("gpu:run");
    recording.readTimes(in.name, timer.on);
    Textures t = ReadTextures(recording, out, in, prepared);
    timer.lap("gpu:read");
    return t;
}

} // namespace patina::gpu
