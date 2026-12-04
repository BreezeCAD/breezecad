#include "document/ExtrudeFeature.h"

#include "document/Document.h"
#include "document/JsonIO.h"

#include <cmath>
#include <format>
#include <limits>

namespace bz::doc {
namespace {

using json_io::Json;
using json_io::ReadMember;
using json_io::ToJson;

bool ExtentTypeFromId(std::string_view id, ExtentType& out) {
    for (ExtentType e : {ExtentType::Distance, ExtentType::Symmetric, ExtentType::ThroughAll, ExtentType::ToPlane, ExtentType::Asymmetric})
        if (ExtentTypeId(e) == id) {
            out = e;
            return true;
        }
    return false;
}

} // namespace

std::string_view ExtentTypeId(ExtentType extent) {
    switch (extent) {
        case ExtentType::Distance:   return "distance";
        case ExtentType::Symmetric:  return "symmetric";
        case ExtentType::ThroughAll: return "throughAll";
        case ExtentType::ToPlane:    return "toPlane";
        case ExtentType::Asymmetric: return "asymmetric";
    }
    return "distance";
}

void ExtrudeFeature::CollectParameters(std::vector<Parameter*>& out) {
    out.push_back(&distance);
    out.push_back(&taper);
    out.push_back(&distance2);
    // Keep the driving parameters in their existing positions.
    for (Parameter& reference : depthReferences) out.push_back(&reference);
}

void ExtrudeFeature::SetManualDistance(const Document& doc, std::string expression, std::optional<double> depth) {
    if (HasMeasuredExtent()) {
        if (depth && std::isfinite(*depth) && *depth != 0) {
            const double length = std::abs(*depth);
            depthReferences.push_back({.name = distance.name.empty() ? doc.NextParameterName() : distance.name,
                                       .expression = std::format("{:.{}g} mm", length, std::numeric_limits<double>::max_digits10),
                                       .quantity = Quantity::Length, .value = length, .error = {}});
            distance.name = doc.NextParameterName();
            reversed = *depth < 0;
        }
        if (distance.name.empty()) distance.name = doc.NextParameterName();
        extent = ExtentType::Distance;
    }
    distance.expression = std::move(expression);
}

void ExtrudeFeature::SaveFields(Json& out) const {
    SaveSolidFields(out);
    out["extent"]   = ExtentTypeId(extent);
    out["reversed"] = reversed;
    out["distance"] = ToJson(distance);
    out["taper"]    = ToJson(taper);
    if (extent == ExtentType::Asymmetric) out["distance2"] = ToJson(distance2);   // added in 0.2.2, optional
    if (!depthReferences.empty()) {
        Json references = Json::array();
        for (const Parameter& reference : depthReferences) references.push_back(ToJson(reference));
        out["depthReferences"] = std::move(references);
    }
    if (extent == ExtentType::ToPlane) {
        if (toPlane) out["toPlane"] = toPlane.value;
        if (toFace.IsSet()) {
            Json face = ToJson(toFace);
            if (toFaceBody) face["body"] = ToJson(toFaceBody);
            out["toFace"] = std::move(face);
        }
        if (toContext)   // 0.2.5: a face of another part of an assembly
            out["toContext"] = {{"assembly", toContext->assembly},
                                {"component", toContext->component.value},
                                {"face", ToJson(toContext->face)},
                                {"plane", ToJson(toContext->plane)},
                                {"componentName", toContext->componentName},
                                {"adaptive", toContext->adaptive}};
    }
}

Status ExtrudeFeature::LoadFields(const Json& in) {
    ExtrudeFeature f;
    if (Status s = f.LoadSolidFields(in, "Выдавливание"); !s) return s;
    std::string ext = "distance";
    if (!ReadMember(in, "extent", ext) || !ReadMember(in, "reversed", f.reversed) || !ReadMember(in, "distance", f.distance) ||
        !ReadMember(in, "taper", f.taper) || !ReadMember(in, "distance2", f.distance2))
        return Error{"Выдавливание: повреждены параметры"};
    if (!ExtentTypeFromId(ext, f.extent)) return Error{std::format("Выдавливание: неизвестный способ «{}»", ext)};
    if (const auto it = in.find("depthReferences"); it != in.end()) {
        if (!it->is_array()) return Error{"Выдавливание: повреждены измеренные глубины"};
        for (const Json& entry : *it) {
            Parameter reference;
            if (!json_io::Read(entry, reference) || reference.name.empty() || reference.quantity != Quantity::Length)
                return Error{"Выдавливание: повреждены измеренные глубины"};
            f.depthReferences.push_back(std::move(reference));
        }
    }
    if (const auto it = in.find("toPlane"); it != in.end() && it->is_number_unsigned()) f.toPlane = ObjectId{it->get<std::uint64_t>()};
    if (const auto it = in.find("toFace"); it != in.end()) {
        if (!json_io::Read(*it, f.toFace) || !ReadMember(*it, "body", f.toFaceBody) ||
            f.toFaceBody.value >= IdGenerator::kLargest)
            return Error{"Выдавливание: повреждена грань «до»"};
    }
    if (const auto it = in.find("toContext"); it != in.end() && it->is_object()) {
        ContextPlane c;
        c.assembly = it->value("assembly", std::string{});
        c.component = ObjectId{it->value("component", std::uint64_t{0})};
        c.componentName = it->value("componentName", std::string{});
        c.adaptive = it->value("adaptive", true);
        const auto face = it->find("face");
        const auto plane = it->find("plane");
        if (face == it->end() || plane == it->end() || !json_io::Read(*face, c.face) || !json_io::Read(*plane, c.plane))
            return Error{"Выдавливание: повреждена грань «до» другой детали"};
        f.toContext = std::move(c);
    }

    sketch    = f.sketch;
    profiles  = std::move(f.profiles);
    operation = f.operation;
    extent    = f.extent;
    reversed  = f.reversed;
    distance  = std::move(f.distance);
    taper     = std::move(f.taper);
    distance2 = std::move(f.distance2);
    depthReferences = std::move(f.depthReferences);
    toPlane   = f.toPlane;
    toFace    = f.toFace;
    toFaceBody = f.toFaceBody;
    toContext = std::move(f.toContext);
    return Status::Ok();
}

} // namespace bz::doc
