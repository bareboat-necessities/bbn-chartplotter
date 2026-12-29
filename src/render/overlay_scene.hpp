/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/overlays.hpp"
#include "render/screen_overlay.hpp"
#include "scheduler/resource_manager.hpp"

#include <functional>
#include <map>
#include <set>
#include <span>
#include <unordered_set>

namespace chart {

struct OverlayDraw {
    OverlayId id{};
    Bounds bounds;
    Point translation;          // Logical pixels from the mesh's reference camera.
    std::uint32_t firstVertex{};
    std::uint32_t vertexCount{};
    std::uint64_t meshRevision{};
    int zOrder{};
    int priority{};
    bool safetyCritical{};
    bool pickable{};
    std::shared_ptr<const OverlayImage> image;
    std::span<const Vertex> vertices;
    // Generated screen masks pick covered texels, not their bounding quad.
    bool coverageMask{};
};

// CPU scene in SDL logical pixels. A rendered snapshot supplies matching picks.
class OverlayScene {
public:
    using TerrainProjector = std::function<Point(Point)>;

    explicit OverlayScene(std::shared_ptr<ResourceManager> resources = {}) : resources_(std::move(resources)) {}

    OverlayBatchResult apply(OverlayBatch batch);
    void project(const ChartCoordinates& coordinates, View view, Point size,
                 std::span<const Bounds> occupied, std::uint64_t terrainRevision,
                 const TerrainProjector& projectTerrain = {});
    [[nodiscard]] bool hasTerrainOverlays() const;
    // The images that need a texture.
    [[nodiscard]] std::unordered_set<const OverlayImage*> images() const;
    void present();
    [[nodiscard]] std::vector<OverlayHit> pickPresented(Point logical, double tolerance) const;
    [[nodiscard]] std::size_t vertexCapacity() const { return vertexCapacity_; }
    [[nodiscard]] std::span<const OverlayDraw> draws() const { return draws_; }
    [[nodiscard]] std::span<const Bounds> reservations() const { return reserved_; }
    [[nodiscard]] std::span<const OverlayId> resourceLimited() const { return resourceLimited_; }
    [[nodiscard]] std::size_t rejectedUpdates() const { return rejected_.size(); }
    [[nodiscard]] bool projectionPending() const { return projectionPending_; }
    [[nodiscard]] std::uint64_t rebuiltMeshes() const { return rebuiltMeshes_; }
    [[nodiscard]] std::uint64_t rebuiltVertices() const { return rebuiltVertices_; }

private:
    struct Polygon {
        std::vector<std::vector<Point>> paths;
        std::vector<std::array<Point, 3>> triangles;
    };
    using Shape = std::variant<Point, std::vector<Point>, Polygon>;
    struct Component {
        Shape shape;
        Bounds bounds;
    };
    struct Geometry {
        std::vector<Component> shapes;
        Bounds bounds;
        Point anchor;
        Point forward;
        std::array<Point, 4> corners;
        bool preparedFill{};
        ResourceReservation charge;
    };
    // The text of a geographic label at one size, around the origin.
    struct Label {
        ScreenOverlayRaster raster;
        Point pixelsPerLogical;
    };
    struct ImageCharge {
        std::shared_ptr<const OverlayImage> image;
        ResourceReservation charge;
    };
    struct Mesh {
        std::vector<Vertex> vertices;
        Bounds bounds;
        std::optional<ScreenOverlayRaster> screenRaster;
        std::shared_ptr<const Label> label;
        ResourceReservation charge;

        [[nodiscard]] const ScreenOverlayRaster* mask() const {
            return label ? &label->raster : screenRaster ? &*screenRaster : nullptr;
        }
    };
    struct Entry {
        DynamicOverlay overlay;
        std::shared_ptr<const Geometry> geometry;
        std::shared_ptr<const Label> label;
        std::shared_ptr<const ImageCharge> imageCharge;
        ResourceReservation sourceCharge;
        std::shared_ptr<const Mesh> mesh;
        std::uint64_t meshRevision{};
        std::uint32_t first{};
        std::uint32_t capacity{};
        bool meshDirty{true};
    };

    [[nodiscard]] std::optional<Entry> prepare(DynamicOverlay overlay, const Entry* previous);
    void rebuild(Entry& entry, const ChartCoordinates& coordinates, View view, Point size,
                 const TerrainProjector& projectTerrain);
    void release(std::uint32_t first, std::uint32_t capacity);
    void allocate(Entry& entry, std::uint32_t vertices);

    std::shared_ptr<ResourceManager> resources_;
    std::map<OverlayId, Entry> entries_;
    std::map<const OverlayImage*, std::weak_ptr<const ImageCharge>> imageCharges_;
    std::map<std::uint32_t, std::uint32_t> freeVertices_;
    std::uint32_t vertexCapacity_{};
    std::vector<Entry*> candidates_;
    bool orderDirty_{true};
    std::vector<std::shared_ptr<const Mesh>> drawnMeshes_;
    std::vector<std::shared_ptr<const ImageCharge>> drawnImages_;
    std::vector<OverlayDraw> draws_;
    std::vector<std::shared_ptr<const Mesh>> presentedMeshes_;
    std::vector<std::shared_ptr<const ImageCharge>> presentedImages_;
    std::vector<OverlayDraw> presentedDraws_;
    bool presentationPending_{};
    std::vector<Bounds> reserved_;
    std::vector<OverlayId> resourceLimited_;
    std::set<OverlayId> rejected_;
    bool projectionPending_{};
    std::optional<View> referenceView_;
    std::optional<View> view_;
    Point size_;
    Point pixelsPerLogical_;
    std::uint64_t terrainRevision_{};
    std::uint64_t nextRevision_{};
    std::uint64_t rebuiltMeshes_{};
    std::uint64_t rebuiltVertices_{};
};

} // namespace chart
