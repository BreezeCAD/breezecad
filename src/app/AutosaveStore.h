#pragma once
#include "core/Expected.h"
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>
namespace bz::app {
struct RecoverableDocument {
    std::filesystem::path folder;     ///< autosave folder of the document
    std::filesystem::path copy;       ///< newest copy to open
    std::filesystem::path original;   ///< the file it belongs to (empty if never saved)
    std::string           title;
    std::string           savedAt;    ///< "08.10 21:40"
    /// An assembly: its parts edited in it (in place, made in it, followed
    /// adaptively) as they stood — kept in memory there, not in their files.
    struct Part {
        std::filesystem::path file;      ///< where it is written on save
        std::filesystem::path copy;      ///< its copy in the autosave folder
        bool                  created = false;
        bool operator==(const Part&) const = default;
    };
    std::vector<Part> parts;
    bool metadataMissing = false;
    bool partial = false;
    bool sourceChanged = false; ///< original or edited part no longer matches the saved base
    std::string snapshot;       ///< fingerprint of the selection as seen by the recovery screen
    bool operator==(const RecoverableDocument&) const = default;
};

using RecoveryWriter=std::function<Expected<RecoverableDocument>(const std::filesystem::path&)>;
Status CommitRecovery(const std::filesystem::path& folder,const RecoveryWriter& write);
std::optional<RecoverableDocument> FindRecovery(const std::filesystem::path& folder);
bool RevalidateRecovery(const RecoverableDocument& selected);
} // namespace bz::app
