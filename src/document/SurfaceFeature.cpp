#include "document/SurfaceFeature.h"

#include "document/JsonIO.h"
#include "document/Origin.h"

#include <utility>

namespace bz::doc {
using json_io::ReadMember;
using json_io::ToJson;

void SurfaceExtrudeFeature::SaveFields(nlohmann::json& out) const {
    out["sketch"] = ToJson(sketch);
    out["distance"] = ToJson(distance);
    out["reversed"] = reversed;
}

Status SurfaceExtrudeFeature::LoadFields(const nlohmann::json& in) {
    SurfaceExtrudeFeature loaded;
    if (!ReadMember(in, "sketch", loaded.sketch) || !ReadMember(in, "distance", loaded.distance) ||
        !ReadMember(in, "reversed", loaded.reversed) || loaded.distance.quantity != Quantity::Length)
        return Error{"Поверхность: повреждены параметры"};
    sketch = loaded.sketch;
    distance = std::move(loaded.distance);
    reversed = loaded.reversed;
    return Status::Ok();
}

void SurfaceThickenFeature::SaveFields(nlohmann::json& out) const {
    out["surface"] = ToJson(surface);
    out["thickness"] = ToJson(thickness);
    out["reversed"] = reversed;
}

Status SurfaceThickenFeature::LoadFields(const nlohmann::json& in) {
    SurfaceThickenFeature loaded;
    if (!ReadMember(in, "surface", loaded.surface) || !ReadMember(in, "thickness", loaded.thickness) ||
        !ReadMember(in, "reversed", loaded.reversed) || loaded.thickness.quantity != Quantity::Length)
        return Error{"Утолщение поверхности: повреждены параметры"};
    surface = loaded.surface;
    thickness = std::move(loaded.thickness);
    reversed = loaded.reversed;
    return Status::Ok();
}

void SurfaceLoftFeature::SaveFields(nlohmann::json& out) const {
    out["sections"] = nlohmann::json::array();
    for (ObjectId id : sections) out["sections"].push_back(ToJson(id));
    out["ruled"] = ruled;
}

namespace {
Status ReadIds(const nlohmann::json& in, const char* field, std::vector<ObjectId>& out) {
    auto it = in.find(field);
    if (it == in.end() || !it->is_array()) return Error{"Поверхность: повреждён список ссылок"};
    std::vector<ObjectId> parsed;
    for (const auto& entry : *it) {
        ObjectId id;
        if (!json_io::Read(entry, id)) return Error{"Поверхность: повреждена ссылка"};
        parsed.push_back(id);
    }
    out = std::move(parsed);
    return Status::Ok();
}
} // namespace

Status SurfaceLoftFeature::LoadFields(const nlohmann::json& in) {
    SurfaceLoftFeature loaded;
    if (!ReadIds(in, "sections", loaded.sections) || !ReadMember(in, "ruled", loaded.ruled))
        return Error{"Лофт поверхности: повреждены параметры"};
    sections = std::move(loaded.sections);
    ruled = loaded.ruled;
    return Status::Ok();
}

void SurfaceFillFeature::SaveFields(nlohmann::json& out) const { out["sketch"] = ToJson(sketch); }
Status SurfaceFillFeature::LoadFields(const nlohmann::json& in) {
    if (!ReadMember(in, "sketch", sketch)) return Error{"Заполнение поверхности: повреждена ссылка"};
    return Status::Ok();
}

void SurfaceSewFeature::SaveFields(nlohmann::json& out) const {
    out["surfaces"] = nlohmann::json::array();
    for (ObjectId id : surfaces) out["surfaces"].push_back(ToJson(id));
}
Status SurfaceSewFeature::LoadFields(const nlohmann::json& in) { return ReadIds(in, "surfaces", surfaces); }

std::vector<ObjectId> SurfaceTrimFeature::Dependencies() const {
    if (plane && !origin::IsOriginElement(plane)) return {surface, plane};
    return {surface};
}
void SurfaceTrimFeature::SaveFields(nlohmann::json& out) const {
    out["surface"] = ToJson(surface);
    out["plane"] = ToJson(plane);
    out["flipped"] = flipped;
}
Status SurfaceTrimFeature::LoadFields(const nlohmann::json& in) {
    SurfaceTrimFeature loaded;
    if (!ReadMember(in, "surface", loaded.surface) || !ReadMember(in, "plane", loaded.plane) || !ReadMember(in, "flipped", loaded.flipped))
        return Error{"Обрезка поверхности: повреждены параметры"};
    surface = loaded.surface;
    plane = loaded.plane;
    flipped = loaded.flipped;
    return Status::Ok();
}

} // namespace bz::doc
