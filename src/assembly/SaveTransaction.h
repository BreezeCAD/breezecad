#pragma once
#include "core/Expected.h"
#include <filesystem>
#include <functional>
#include <optional>
#include <memory>
#include <string>
#include <vector>
namespace bz::assembly {
struct SaveImage {
    std::filesystem::path target;
    std::string bytes;
    bool replace;
    std::optional<std::string> expectedOld; // empty string means expected absence
};
// A desktop process holds this lease from startup until all readers close.
std::shared_ptr<void> AcquireAssemblyProfileLease(const std::filesystem::path& profile);
// Must be called before documents are loaded. Failure means no safe reading.
Status RecoverAssemblySave(const std::filesystem::path& profile);
// All targets must be inside the assembly's folder, in publication order.
// BZA is last. Checkpoint is an internal test seam, not a production failpoint.
Status SaveAssemblyImages(const std::filesystem::path& profile, const std::filesystem::path& assembly,
                          const std::vector<SaveImage>& images,
                          const std::function<void(std::size_t)>& checkpoint = {});
}
