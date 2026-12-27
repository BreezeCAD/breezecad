#pragma once
// Exact, zero-thickness surfaces and their conversion to solids. Unlike a
// SketchSolidFeature, surface extrusion accepts an open chain.

#include "document/Feature.h"

namespace bz::doc {

class SurfaceExtrudeFeature final : public FeatureBase<SurfaceExtrudeFeature> {
public:
    static constexpr std::string_view kType = "surface-extrude";

    ObjectId  sketch;
    Parameter distance{.name = "", .expression = "10", .quantity = Quantity::Length, .value = 10.0, .error = {}};
    bool      reversed = false;

    std::string_view Type() const override { return kType; }
    std::vector<ObjectId> Dependencies() const override { return {sketch}; }
    void CollectParameters(std::vector<Parameter*>& out) override { out.push_back(&distance); }
    void SaveFields(nlohmann::json& out) const override;
    Status LoadFields(const nlohmann::json& in) override;
};

class SurfaceThickenFeature final : public FeatureBase<SurfaceThickenFeature> {
public:
    static constexpr std::string_view kType = "surface-thicken";

    ObjectId  surface;   ///< feature that made the surface (not a picked approximate face)
    Parameter thickness{.name = "", .expression = "1", .quantity = Quantity::Length, .value = 1.0, .error = {}};
    bool      reversed = false;

    std::string_view Type() const override { return kType; }
    std::vector<ObjectId> Dependencies() const override { return {surface}; }
    void CollectParameters(std::vector<Parameter*>& out) override { out.push_back(&thickness); }
    void SaveFields(nlohmann::json& out) const override;
    Status LoadFields(const nlohmann::json& in) override;
};

/// Ordered open or closed sketch sections, without end caps.
class SurfaceLoftFeature final : public FeatureBase<SurfaceLoftFeature> {
public:
    static constexpr std::string_view kType = "surface-loft";
    std::vector<ObjectId> sections;
    bool ruled = false;
    std::string_view Type() const override { return kType; }
    std::vector<ObjectId> Dependencies() const override { return sections; }
    void SaveFields(nlohmann::json& out) const override;
    Status LoadFields(const nlohmann::json& in) override;
};

/// Cap a single closed planar sketch wire with an exact planar face.
class SurfaceFillFeature final : public FeatureBase<SurfaceFillFeature> {
public:
    static constexpr std::string_view kType = "surface-fill";
    ObjectId sketch;
    std::string_view Type() const override { return kType; }
    std::vector<ObjectId> Dependencies() const override { return {sketch}; }
    void SaveFields(nlohmann::json& out) const override;
    Status LoadFields(const nlohmann::json& in) override;
};

/// Select exact sheets to sew into one watertight solid; no automatic patching.
class SurfaceSewFeature final : public FeatureBase<SurfaceSewFeature> {
public:
    static constexpr std::string_view kType = "surface-sew";
    std::vector<ObjectId> surfaces;
    std::string_view Type() const override { return kType; }
    std::vector<ObjectId> Dependencies() const override { return surfaces; }
    void SaveFields(nlohmann::json& out) const override;
    Status LoadFields(const nlohmann::json& in) override;
};
/// Trim one exact open sheet by an origin/work plane, keep one side.
class SurfaceTrimFeature final : public FeatureBase<SurfaceTrimFeature> {
public:
    static constexpr std::string_view kType = "surface-trim";
    ObjectId surface;
    ObjectId plane;
    bool flipped = false;   ///< keep the positive-normal side
    std::string_view Type() const override { return kType; }
    std::vector<ObjectId> Dependencies() const override;
    void SaveFields(nlohmann::json& out) const override;
    Status LoadFields(const nlohmann::json& in) override;
};
} // namespace bz::doc
