#pragma once

#include "app/features/FeatureOperationEditor.h"
#include "core/I18n.h"

namespace bz::app {

class SurfaceExtrudeEditor final : public FeatureOperationEditor {
public:
    void StartNew(AppContext& app, Session& session);
    bool CanEdit(const doc::Feature& f) const override;
    const char* Title() const override { return Tr("Поверхность"); }
    const char* Icon() const override { return "surface-extrude"; }
    std::string Hint() const override;
    bool HasApply() const override { return false; }
    void DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) override;

protected:
    void LoadTexts(const doc::Feature& f) override;
    void DrawBody(AppContext& app, Session& session, doc::Feature& f, float width) override;

private:
    std::string myDistance;
};

class SurfaceThickenEditor final : public FeatureOperationEditor {
public:
    void StartNew(AppContext& app, Session& session);
    bool CanEdit(const doc::Feature& f) const override;
    const char* Title() const override { return Tr("Утолщение поверхности"); }
    const char* Icon() const override { return "surface-thicken"; }
    std::string Hint() const override;
    bool HasApply() const override { return false; }
    void DrawInViewport(AppContext&, Session&, const ViewportFrame&) override {}

protected:
    void LoadTexts(const doc::Feature& f) override;
    void DrawBody(AppContext& app, Session& session, doc::Feature& f, float width) override;

private:
    std::string myThickness;
};


class SurfaceLoftEditor final : public FeatureOperationEditor {
public:
    void StartNew(AppContext& app, Session& session);
    bool CanEdit(const doc::Feature& f) const override;
    const char* Title() const override { return Tr("Лофт поверхности"); }
    const char* Icon() const override { return "surface-loft"; }
    std::string Hint() const override;
    bool HasApply() const override { return false; }
    void DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) override ;
protected:
    void LoadTexts(const doc::Feature&) override {}
    void DrawBody(AppContext& app, Session& session, doc::Feature& f, float width) override;
};

class SurfaceFillEditor final : public FeatureOperationEditor {
public:
    void StartNew(AppContext& app, Session& session);
    bool CanEdit(const doc::Feature& f) const override;
    const char* Title() const override { return Tr("Заполнение поверхности"); }
    const char* Icon() const override { return "surface-fill"; }
    std::string Hint() const override;
    bool HasApply() const override { return false; }
    void DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) override ;
protected:
    void LoadTexts(const doc::Feature&) override {}
    void DrawBody(AppContext& app, Session& session, doc::Feature& f, float width) override;
};

class SurfaceSewEditor final : public FeatureOperationEditor {
public:
    void StartNew(AppContext& app, Session& session);
    bool CanEdit(const doc::Feature& f) const override;
    const char* Title() const override { return Tr("Сшить в тело"); }
    const char* Icon() const override { return "surface-sew"; }
    std::string Hint() const override;
    bool HasApply() const override { return false; }
    void DrawInViewport(AppContext&, Session&, const ViewportFrame&) override {}
protected:
    void LoadTexts(const doc::Feature&) override {}
    void DrawBody(AppContext& app, Session& session, doc::Feature& f, float width) override;
};

class SurfaceTrimEditor final : public FeatureOperationEditor {
public:
    void StartNew(AppContext& app, Session& session);
    bool CanEdit(const doc::Feature& f) const override;
    const char* Title() const override { return Tr("Обрезка поверхности"); }
    const char* Icon() const override { return "surface-trim"; }
    std::string Hint() const override;
    bool HasApply() const override { return false; }
    void DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) override;
protected:
    void LoadTexts(const doc::Feature&) override {}
    void DrawBody(AppContext& app, Session& session, doc::Feature& f, float width) override;
};

} // namespace bz::app
