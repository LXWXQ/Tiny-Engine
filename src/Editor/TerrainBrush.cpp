#include "Editor/TerrainBrush.h"

namespace editor
{

bool TerrainBrushStroke::begin(Scene& scene)
{
    entries.clear();
    strokeActive = false;

    auto view = scene.getRegistry().view<TerrainComponent>();
    for (entt::entity entity : view)
    {
        Scene::TerrainEditSnapshot snapshot;
        if (!scene.captureTerrainEdits(entity, snapshot))
            continue;
        Entry entry;
        entry.entity = entity;
        entry.before = std::move(snapshot);
        entries.push_back(std::move(entry));
    }

    strokeActive = !entries.empty();
    return strokeActive;
}

bool TerrainBrushStroke::apply(Scene& scene,
                               const terrain::TerrainBrushSettings& brush,
                               Scene::TerrainSculptResult& outResult,
                               std::string& errorMessage)
{
    if (!strokeActive)
    {
        errorMessage = "terrain brush stroke is not active";
        return false;
    }
    return scene.sculptTerrain(brush, outResult, errorMessage);
}

std::unique_ptr<Command> TerrainBrushStroke::end(Scene& scene)
{
    if (!strokeActive)
        return nullptr;

    std::vector<TerrainBrushCommand::EntityEdits> edits;
    for (const Entry& entry : entries)
    {
        Scene::TerrainEditSnapshot after;
        if (!scene.captureTerrainEdits(entry.entity, after))
            continue;
        if (after == entry.before)
            continue;
        TerrainBrushCommand::EntityEdits committed;
        committed.entity = entry.entity;
        committed.before = entry.before;
        committed.after = std::move(after);
        edits.push_back(std::move(committed));
    }

    entries.clear();
    strokeActive = false;
    if (edits.empty())
        return nullptr;
    return std::make_unique<TerrainBrushCommand>(scene, std::move(edits));
}

void TerrainBrushStroke::cancel()
{
    entries.clear();
    strokeActive = false;
}

} // namespace editor
