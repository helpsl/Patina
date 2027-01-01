#pragma once

// A part's bake on the graphics card: every step from the atlas on, read back once as finished
// 8-bit images. The same wear as the CPU's (bake.cpp), which stays the reference: see README.md, "On the GPU".

#include <patina/bake.hpp>

#include <optional>

namespace patina::gpu {

struct PartInput {
    const char* name;
    const Mesh& mesh;                 // laid out
    const Atlas& atlas;
    const Pose& pose;
    const Look& look;
    const PointCloud::Box& clip;      // where its own surface is sampled
    const PointCloud::Box& near;      // and what is round it (itself), for the enclosure
    uint64_t nearSeed;
    float reach;                      // the exposure rays': 0: none
    bool normals;                     // the normal maps are wanted
    const std::vector<Contact>& contacts;
    const BakeOptions& options;
};

// Nothing if there is no device, PATINA_DEVICE says cpu, or it failed (said once on stderr): the CPU is to do it.
// PATINA_DEVICE=gpu: a failure is thrown instead. A mistake in the look throws as on the CPU.
std::optional<Textures> Bake(const PartInput& part, std::string& why);   // (none: `why`, if there is a reason)
// Whether the device is to be used where PATINA_DEVICE doesn't say (it is, until told).
void UseDevice(bool use);
// How long a submission may be and how long the card is left alone after each, in ns (0, 0: as fast as it goes).
void SetPace(double submission, double idle);
// The memory the bakes may keep and use (0: as much as they take by themselves); and the longest submission so far, in ns, which
// is then forgotten if `restart`. (Device's MostMemory, LongestSubmission.)
void SetMostMemory(uint64_t bytes);
double LongestSubmission(bool restart);
// The memory kept between bakes given back.
void ReleaseMemory();
// The device closed (see patina_shutdown).
void Close();
// How many are worth having in flight (1: the CPU bakes).
uint32_t BakesAtOnce();

// For the tests: the next bake meets this (LostTogether: once another is at work beside it); what failed before is
// forgotten first, unless told otherwise.
enum class Failure { None, NoDevice, Lost, LostTogether, Slow, Memory };
void FailNext(Failure what, bool forget = true);
// For the tests: every stage in dispatches of so many groups (or rows of them), whatever its pace (0: by its pace).
void DispatchGroups(uint32_t groups);
// For the tests: a card on which every wave of dispatches takes so much longer to start, in ns, as far as the pace is told; and how
// long all the waves of the last bake took on it.
void WaveStarts(double ns);
double LastBake();
// For the tests: how many bakes the device has done (their bytes don't tell: the CPU's are the same).
uint64_t BakesDone();
// For the benchmark: what the bakes are done on; nothing if there is no such device, and why.
std::string DeviceName(std::string& why);

} // namespace patina::gpu
