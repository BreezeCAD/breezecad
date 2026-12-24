// SPDX-License-Identifier: MPL-2.0
// Test-only consumer of BreezeCAD's module ABI. Models are generated in the host.
#include "modules/bz_module.h"
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <unistd.h>
#include <vector>

namespace {
using Json = nlohmann::json;

const BzHostApi* host = nullptr;
std::filesystem::path output;
int stage = 0;
bool profiles = false;
constexpr auto kBridgeRequired = "MikeView bridge required: view.render look profiles are unavailable";

Json Request(const char* command, const Json& args = Json::object()) {
    const std::string request = Json{{"command", command}, {"args", args}}.dump();
    const char* reply = nullptr;
    if (host->execute(request.c_str(), &reply) != BZ_OK || !reply)
        throw std::runtime_error(std::string(command) + ": no reply");
    return Json::parse(reply);
}

Json Call(const char* command, const Json& args = Json::object()) {
    const Json reply = Request(command, args);
    if (!reply.at("ok").get<bool>()) throw std::runtime_error(std::string(command) + ": " + reply.dump());
    return reply.at("result");
}

void Write(const std::filesystem::path& path, const Json& value) {
    std::ofstream file(output / path, std::ios::binary);
    file << value.dump() << '\n';
    file.close();
    if (!file) throw std::runtime_error("cannot write " + path.string());
}

Json Rectangle(double x, double y, double width, double height) {
    return {{"type", "rectangle"}, {"center", {x, y}}, {"width", width}, {"height", height}, {"dimensions", false}};
}

Json Circle(double x, double y) {
    return {{"type", "circle"}, {"center", {x, y}}, {"radius", 5}, {"dimensions", false}};
}

Json Extrude(const char* name, const Json& items, Json args) {
    const auto sketch = Call("sketch.create", {{"plane", "XY"}, {"name", std::string(name) + " sketch"}}).at("id");
    Call("sketch.add", {{"sketch", sketch}, {"items", items}});
    args["sketch"] = sketch;
    args["name"] = name;
    return Call("feature.extrude", args);
}

bool HasProfiles() {
    for (const auto& command : Call("commands.list")) {
        if (command.at("name") != "view.render") continue;
        const auto& properties = command.at("inputSchema").at("properties");
        if (!properties.contains("look")) return false;
        const auto values = properties.at("look").value("enum", Json::array());
        bool lite = false;
        bool studio = false;
        for (const auto& value : values) {
            lite |= value == "glass_lite";
            studio |= value == "cinematic";
        }
        return lite && studio;
    }
    return false;
}

Json ProfileCapture(const Json& args) {
    if (!profiles) return {{"ok", false}, {"error", kBridgeRequired}};
    return Request("view.render", args);
}

int32_t CaptureCommand(const char* args, const char** reply) {
    static std::string response;
    try {
        profiles = HasProfiles();
        response = ProfileCapture(Json::parse(args)).dump();
    } catch (const std::exception& error) {
        response = Json{{"ok", false}, {"error", error.what()}}.dump();
    }
    *reply = response.c_str();
    return BZ_OK;
}

void MakeScene() {
    Call("app.new_part");
    const auto shell = Extrude("Vented cover", Json::array({Rectangle(0, 0, 84, 60), Circle(-23, 8), Circle(23, 8)}),
                               {{"operation", "new_body"}, {"distance", 2}}).at("id");
    Extrude("Cover skirt", Json::array({Rectangle(0, 0, 84, 60), Rectangle(0, 0, 78, 54)}),
            {{"operation", "join"}, {"extent", "asymmetric"}, {"distance", 0.5}, {"distance2", 10}});
    const auto insert = Extrude("Opaque insert", Json::array({Rectangle(0, -5, 31, 22)}),
                                {{"operation", "new_body"}, {"distance", 7}, {"reversed", true}}).at("id");
    Call("part.set_appearance", {{"body", shell}, {"color", "#75B9E450"}, {"finish", "glass"}});
    Call("part.set_appearance", {{"body", insert}, {"color", "#DC411C"}, {"finish", "matte"}});
}

Json Model() {
    return {{"properties", Call("part.properties")}, {"tree", Call("part.tree")},
            {"faces", Call("part.faces").at("faces")}, {"appearances", Call("appearance.list").at("document")}};
}

Json CurrentCamera() {
    return Call("view.set").at("camera");
}

long ResidentKib() {
    long total = 0, resident = 0;
    std::ifstream statm("/proc/self/statm");
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (!(statm >> total >> resident) || pageSize <= 0) throw std::runtime_error("RSS unavailable");
    return resident * (pageSize / 1024);
}

Json Capture(const char* id, const char* look, const char* background, Json& timings, int repeats = 1) {
    host->log(BZ_LOG_INFO, (std::string("MikeView frame: ") + id).c_str());
    std::vector<double> milliseconds;
    std::vector<long> rssKib;
    Json last;
    for (int i = 0; i < repeats; ++i) {
        const auto started = std::chrono::steady_clock::now();
        Json args = {{"background", background}, {"width", 480}, {"height", 360},
                     {"floor", false}, {"edges", false}};
        if (std::string_view(look) == "default") last = Call("view.render", args);
        else {
            args["look"] = look;
            const auto frame = ProfileCapture(args);
            if (!frame.at("ok").get<bool>()) throw std::runtime_error(frame.at("error").get<std::string>());
            last = frame.at("result");
        }
        milliseconds.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
        rssKib.push_back(ResidentKib());
    }
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) throw std::runtime_error("getrusage failed");
    timings[id] = {{"capture_ms", milliseconds}, {"resident_rss_kib", rssKib}, {"process_peak_rss_kib", usage.ru_maxrss}};
    Write(std::string(id) + ".json", last);
    return last;
}

void RecordLegacy() {
    const auto top = Call("view.set", {{"view", "top"}, {"style", "wireframe"}}).at("camera");
    const auto before = Model();
    Json timings = Json::object();
    const auto baseline = Capture("stock-front-dark", "default", "dark", timings);
    const Json args = {{"look", "cinematic"}, {"background", "dark"}, {"width", 480}, {"height", 360},
                       {"floor", false}, {"edges", false}};
    if (Call("view.render", args) != baseline)
        throw std::runtime_error("legacy host did not return the ordinary PNG for an unknown look");
    const auto refused = ProfileCapture(args);
    if (refused.at("ok").get<bool>() || refused.at("error") != kBridgeRequired)
        throw std::runtime_error("module did not report the missing bridge");
    if (top != CurrentCamera() || before != Model()) throw std::runtime_error("legacy control modified the scene");
    Write("scene.json", {{"geometry", before}, {"front_camera", top}, {"timings", timings},
                         {"legacy_ignored_look", true}, {"module_error", kBridgeRequired}});
}

void RecordScene() {
    if (Request("view.render", {{"look", "invalid"}}).at("ok").get<bool>())
        throw std::runtime_error("invalid look accepted");
    const auto top = Call("view.set", {{"view", "top"}, {"style", "wireframe"}}).at("camera");
    const auto before = Model();
    Json timings = Json::object();
    const auto baseline = Capture("stock-front-dark", "default", "dark", timings);
    Capture("lite-front-dark", "glass_lite", "dark", timings, 5);
    Capture("studio-front-dark", "cinematic", "dark", timings, 5);
    Capture("lite-front-light", "glass_lite", "studio", timings);
    Capture("studio-front-light", "cinematic", "studio", timings);
    Capture("mask-front", "glass_lite", "transparent", timings);
    if (top != CurrentCamera()) throw std::runtime_error("the front camera changed during capture");
    if (baseline != Call("view.render", {{"background", "dark"}, {"width", 480}, {"height", 360},
                                         {"floor", false}, {"edges", false}}))
        throw std::runtime_error("default capture changed after using the new looks");
    const auto checkpoint = Model();
    if (before != checkpoint) throw std::runtime_error("front capture changed the document");
    Write("scene.json", {{"geometry", checkpoint}, {"front_camera", top}, {"timings", timings}});
    const auto iso = Call("view.set", {{"view", "iso"}}).at("camera");
    Capture("lite-iso-dark", "glass_lite", "dark", timings);
    Capture("stock-iso-dark", "default", "dark", timings);
    Capture("studio-iso-dark", "cinematic", "dark", timings);
    Capture("studio-iso-light", "cinematic", "studio", timings);
    if (iso != CurrentCamera()) throw std::runtime_error("the oblique camera changed during capture");
    if (before != Model()) throw std::runtime_error("capture changed the document");

    // Negative image control. Change only the synthetic cover's appearance
    // after checking the render-only invariant.
    const auto cover = before.at("tree").at("bodies").at(0).at("id");
    Call("part.set_appearance", {{"body", cover}, {"color", "#75B9E4"}, {"finish", "matte"}});
    if (top != Call("view.set", {{"view", "top"}}).at("camera"))
        throw std::runtime_error("matte control camera differs");
    Capture("matte-front-dark", "cinematic", "dark", timings);
    if (before.at("properties") != Call("part.properties")) throw std::runtime_error("material changed exact geometry");
    // Restore the undo step instead of re-adding an appearance in a different order.
    Call("doc.undo");
    if (before != Model()) throw std::runtime_error("material control did not restore the original document state");

    Write("scene.json", {{"geometry", before}, {"front_camera", top}, {"oblique_camera", iso}, {"timings", timings}});
}

int32_t Init(const BzHostApi* api) {
    if (!BZ_HAS(api, execute) || !BZ_HAS(api, request_main) || !BZ_HAS(api, register_command)) return BZ_EFAIL;
    if (const char* path = std::getenv("BZ_MIKEVIEW_PROBE_OUTPUT")) {
        output = path;
        host = api;
        const auto status = host->register_command(
            R"({"name":"mikeview.probe.capture","description":"MikeView CI profile capture","inputSchema":{"type":"object"},"changes":false})",
            &CaptureCommand);
        if (status != BZ_OK) return status;
        if (!std::filesystem::exists(output / "passed.json")) {
            stage = 0;
            host->request_main();
        }
    }
    return BZ_OK;
}

void Shutdown() {
    if (host) {
        std::ofstream signal(output / "unloaded.txt", std::ios::app);
        signal << "shutdown\n";
    }
    host = nullptr;
}

void Tick() {
    if (!host || stage == 2) return;
    try {
        if (stage++ == 0) {
            profiles = HasProfiles();
            MakeScene();
            host->request_main();
            return;
        }
        if (profiles) RecordScene();
        else RecordLegacy();
        Write("passed.json", {{"profiles", profiles}, {"host_version", host->host_version()}});
    } catch (const std::exception& error) {
        stage = 2;
        host->log(BZ_LOG_ERROR, error.what());
        Write("failed.json", {{"error", error.what()}});
    }
}

const BzModuleApi module{BZ_MODULE_ABI_VERSION, sizeof(BzModuleApi), &Init, &Shutdown, &Tick, nullptr, nullptr};
} // namespace

extern "C" BZ_MODULE_EXPORT const BzModuleApi* bz_module_entry() { return &module; }
