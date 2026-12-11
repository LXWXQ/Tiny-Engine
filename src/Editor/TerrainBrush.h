#pragma once

// ===========================================================================
// B17：地形笔刷的 stroke 会话
//
// 笔刷本身（高度/权重怎么算）在 Terrain/TerrainBrush.cpp。这里只有一件事：
// **把一次拖动收敛成一条命令**。按下时给所有地形拍编辑表快照，拖动时反复落地，
// 抬起时把"变了的地形"做成一条 TerrainBrushCommand。
//
// 为什么不用"每次落笔一条命令"：一次拖动会落几十笔，撤销栈会被灌满，用户要按
// 几十次 Ctrl+Z 才能回到落笔前。撤销的粒度必须等于用户的一次操作。
// ===========================================================================

#include "Editor/Commands.h"
#include "Scene/Scene.h"
#include "Terrain/TerrainBrush.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <memory>
#include <string>
#include <vector>

namespace editor
{

class TerrainBrushStroke
{
public:
    bool active() const { return strokeActive; }

    // 给场景里所有地形拍快照。返回 false = 没有可编辑的地形，不会开始 stroke。
    bool begin(Scene& scene);

    // 落一次笔刷。brush.center 由调用方按射线命中点填好。
    bool apply(Scene& scene, const terrain::TerrainBrushSettings& brush,
               Scene::TerrainSculptResult& outResult, std::string& errorMessage);

    // 结束 stroke。没有改动（笔刷落在空处）时返回 nullptr。
    std::unique_ptr<Command> end(Scene& scene);

    void cancel();

private:
    struct Entry
    {
        entt::entity entity = entt::null;
        Scene::TerrainEditSnapshot before;
    };

    bool strokeActive = false;
    std::vector<Entry> entries;
};

} // namespace editor
