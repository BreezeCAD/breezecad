#include "modules/ModuleHost.h"

#include "core/Log.h"
#include "core/Version.h"
#include "kernel/AssemblyReadApi.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

namespace bz::modules {

namespace {

const kernel::AssemblyReader* gReader = nullptr;
CommandHandler                gCommands;
BuiltinCommandName            gBuiltinName = nullptr;
std::function<void()>         gWake;
std::atomic<bool>             gMainRequested{false};
std::string                   gReply;   ///< what execute() handed out last
std::string                   gConfigDir;
/// Strings handed out by component_at live here until the next call.
std::vector<kernel::ComponentRecord> gComponents;
bool gComponentsFresh = false;

const std::vector<kernel::ComponentRecord>* Components() {
    if (!gReader) return nullptr;
    if (!gComponentsFresh) {
        gComponents      = gReader->Components();
        gComponentsFresh = true;
    }
    return &gComponents;
}

void Copy(const Vec3& v, double out[3]) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}

const char* HostVersion() { return Version(); }

void Log(int32_t level, const char* message) {
    if (!message) return;
    const std::string text = std::string("Модуль: ") + message;
    switch (level) {
        case BZ_LOG_DEBUG: log::Write(log::Level::Debug, text); break;
        case BZ_LOG_WARNING: log::Write(log::Level::Warning, text); break;
        case BZ_LOG_ERROR: log::Write(log::Level::Error, text); break;
        default: log::Write(log::Level::Info, text); break;
    }
}

int32_t AssemblyName(const char** name, const char** designation) {
    if (!gReader) return BZ_ENODATA;
    if (name) *name = gReader->Info().name.c_str();
    if (designation) *designation = gReader->Info().designation.c_str();
    return BZ_OK;
}

int32_t ComponentCount(int32_t* count) {
    if (!count) return BZ_EARGUMENT;
    const auto* all = Components();
    if (!all) return BZ_ENODATA;
    *count = static_cast<int32_t>(all->size());
    return BZ_OK;
}

int32_t ComponentAt(int32_t index, BzComponentInfo* out) {
    if (!out) return BZ_EARGUMENT;
    const auto* all = Components();
    if (!all) return BZ_ENODATA;
    if (index < 0 || static_cast<size_t>(index) >= all->size()) return BZ_ENOTFOUND;
    const kernel::ComponentRecord& c = (*all)[static_cast<size_t>(index)];
    out->id           = c.id.value;
    out->tree_name    = c.treeName.c_str();
    out->path         = c.path.c_str();
    out->designation  = c.designation.c_str();
    out->name         = c.name.c_str();
    out->material     = c.material.c_str();
    out->quantity     = c.quantity;
    out->grounded     = c.grounded ? 1 : 0;
    out->visible      = c.visible ? 1 : 0;
    out->has_geometry = c.hasGeometry ? 1 : 0;
    Copy(c.placement.translation, out->origin);
    Copy(c.placement.rotation.col[0], out->x_axis);
    Copy(c.placement.rotation.col[2], out->z_axis);
    return BZ_OK;
}

int32_t ComponentBounds(uint64_t id, double minXyz[3], double maxXyz[3]) {
    if (!minXyz || !maxXyz) return BZ_EARGUMENT;
    if (!gReader) return BZ_ENODATA;
    if (!gReader->Component(ObjectId{id})) return BZ_ENOTFOUND;
    const auto box = gReader->BoundsOf(ObjectId{id});
    if (!box) return BZ_ENODATA;
    Copy(box->min, minXyz);
    Copy(box->max, maxXyz);
    return BZ_OK;
}

void RequestMain() {
    gMainRequested.store(true);
    if (gWake) gWake();
}

int32_t Execute(const char* request, const char** reply) {
    if (!request || !reply) return BZ_EARGUMENT;
    if (gCommands) {
        gReply = gCommands(request);
    } else {
        gReply = R"({"ok":false,"error":"Команды недоступны: программа ещё не готова"})";
    }
    *reply = gReply.c_str();
    return BZ_OK;
}

const char* ConfigDir() { return gConfigDir.c_str(); }

// --- module windows -----------------------------------------------------------

std::string               gCalling;   ///< the module running now (SetCallingModule)
bool                      gInitializing = false;
std::vector<ModuleCommand> gModuleCommands;
std::vector<ModuleAction> gActions;
std::vector<ModulePanel>  gPanels;
std::vector<ModulePanel>  gSettingsPanels;
std::uint64_t             gUiRevision = 0;

/// Ids: letters, digits, '.', '_', '-'; 1..64 characters.
bool GoodId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}

std::string Text(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

/// Parsed object, or null when `text` is not a JSON object.
nlohmann::json Object(const char* text) {
    if (!text) return nullptr;
    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    return j.is_object() ? j : nlohmann::json(nullptr);
}

int32_t RegisterCommand(const char* json, BzCommandFn run) {
    if (!gInitializing || gCalling.empty()) return BZ_EFAIL;
    const nlohmann::json descriptor = Object(json);
    if (descriptor.is_null() || !run) return BZ_EARGUMENT;
    const std::string name = Text(descriptor, "name");
    const std::string description = Text(descriptor, "description");
    const auto schema = descriptor.find("inputSchema");
    const auto changes = descriptor.find("changes");
    if (!GoodId(name) || description.empty() || schema == descriptor.end() || !schema->is_object() ||
        schema->find("type") == schema->end() || (*schema)["type"] != "object" ||
        changes == descriptor.end() || !changes->is_boolean())
        return BZ_EARGUMENT;

    const std::string tool = CommandToolName(name);
    if (tool == "commands_list" || (gBuiltinName && gBuiltinName(tool)) ||
        std::any_of(gModuleCommands.begin(), gModuleCommands.end(),
                    [&](const ModuleCommand& command) { return CommandToolName(command.name) == tool; }))
        return BZ_EARGUMENT;
    gModuleCommands.push_back({gCalling, name, description, schema->dump(), changes->get<bool>(), run});
    return BZ_OK;
}

int32_t AddAction(const char* json) {
    if (gCalling.empty()) return BZ_EFAIL;
    const nlohmann::json j = Object(json);
    if (j.is_null()) return BZ_EARGUMENT;
    ModuleAction a;
    a.module  = gCalling;
    a.id      = Text(j, "id");
    a.label   = Text(j, "label");
    a.tooltip = Text(j, "tooltip");
    a.icon    = Text(j, "icon");
    a.menu    = Text(j, "menu");
    if (const auto r = j.find("ribbon"); r != j.end() && r->is_object()) {
        a.ribbonTab   = Text(*r, "tab");
        a.ribbonGroup = Text(*r, "group");
    }
    if (!GoodId(a.id) || a.label.empty()) return BZ_EARGUMENT;
    const auto same = std::find_if(gActions.begin(), gActions.end(),
                                   [&](const ModuleAction& o) { return o.module == a.module && o.id == a.id; });
    if (same != gActions.end()) {
        a.enabled = same->enabled;
        *same     = std::move(a);
    } else {
        gActions.push_back(std::move(a));
    }
    ++gUiRevision;
    return BZ_OK;
}

int32_t EnableAction(const char* id, int32_t enabled) {
    if (!id) return BZ_EARGUMENT;
    for (ModuleAction& a : gActions)
        if (a.module == gCalling && a.id == id) {
            if (a.enabled != (enabled != 0)) ++gUiRevision;
            a.enabled = enabled != 0;
            return BZ_OK;
        }
    return BZ_ENOTFOUND;
}

int32_t PublishPanel(const char* json, std::vector<ModulePanel>& panels, bool settings) {
    if (gCalling.empty()) return BZ_EFAIL;
    const nlohmann::json j = Object(json);
    if (j.is_null()) return BZ_EARGUMENT;
    ModulePanel p{gCalling, Text(j, "id"), j.dump()};
    if (!GoodId(p.id)) return BZ_EARGUMENT;
    const auto same = std::find_if(panels.begin(), panels.end(), [&](const ModulePanel& o) {
        return o.module == p.module && (settings || o.id == p.id);
    });
    if (same != panels.end()) *same = std::move(p);
    else panels.push_back(std::move(p));
    ++gUiRevision;
    return BZ_OK;
}

int32_t ShowPanel(const char* json) { return PublishPanel(json, gPanels, false); }
int32_t ShowSettingsPanel(const char* json) { return PublishPanel(json, gSettingsPanels, true); }

int32_t ClosePanel(const char* id) {
    if (!id) return BZ_EARGUMENT;
    const auto before = gPanels.size();
    std::erase_if(gPanels, [&](const ModulePanel& p) { return p.module == gCalling && p.id == id; });
    if (gPanels.size() == before) return BZ_ENOTFOUND;
    ++gUiRevision;
    return BZ_OK;
}

const BzHostApi kHost{
    BZ_MODULE_ABI_VERSION,
    sizeof(BzHostApi),
    &HostVersion,
    &Log,
    &AssemblyName,
    &ComponentCount,
    &ComponentAt,
    &ComponentBounds,
    &RequestMain,
    &Execute,
    &ConfigDir,
    &AddAction,
    &EnableAction,
    &ShowPanel,
    &ClosePanel,
    &RegisterCommand,
    &ShowSettingsPanel,
};

} // namespace

const BzHostApi* HostApi() { return &kHost; }

void SetCommandHandler(CommandHandler handler, BuiltinCommandName builtinName) {
    gCommands = std::move(handler);
    gBuiltinName = builtinName;
}

std::string CommandToolName(std::string_view name) {
    std::string tool(name);
    std::replace(tool.begin(), tool.end(), '.', '_');
    return tool;
}

const std::vector<ModuleCommand>& ModuleCommands() { return gModuleCommands; }

void SetWakeHandler(std::function<void()> wake) { gWake = std::move(wake); }

void SetConfigDir(std::string utf8) { gConfigDir = std::move(utf8); }

bool TakeMainRequest() { return gMainRequested.exchange(false); }

void SetActiveAssembly(const kernel::AssemblyReader* reader) {
    gReader          = reader;
    gComponentsFresh = false;
    gComponents.clear();
}

void SetCallingModule(std::string id, bool initializing) {
    gCalling = std::move(id);
    gInitializing = initializing;
}

const std::string& CallingModule() { return gCalling; }
bool ModuleInitializing() { return gInitializing; }

const std::vector<ModuleAction>& ModuleActions() { return gActions; }

const std::vector<ModulePanel>& ModulePanels() { return gPanels; }
const std::vector<ModulePanel>& ModuleSettingsPanels() { return gSettingsPanels; }

std::uint64_t ModuleUiRevision() { return gUiRevision; }

void DropPanel(const std::string& module, const std::string& id) {
    const auto before = gPanels.size();
    std::erase_if(gPanels, [&](const ModulePanel& p) { return p.module == module && p.id == id; });
    if (gPanels.size() != before) ++gUiRevision;
}

void ForgetModule(const std::string& module) {
    std::erase_if(gModuleCommands, [&](const ModuleCommand& command) { return command.module == module; });
    const auto before = gActions.size() + gPanels.size();
    std::erase_if(gActions, [&](const ModuleAction& a) { return a.module == module; });
    std::erase_if(gPanels, [&](const ModulePanel& p) { return p.module == module; });
    const auto removedSettings = std::erase_if(gSettingsPanels, [&](const ModulePanel& p) { return p.module == module; });
    if (removedSettings || gActions.size() + gPanels.size() != before) ++gUiRevision;
}

} // namespace bz::modules
