#pragma once

#include <string>
#include <vector>

class Scene;

namespace editor
{

// B8：新建文档时可选的一栏场景模板。
// 模板本身是 tools/scenes/templates/<id>.scene.json（场景 JSON + 缩略图），
// 编辑器只负责"载入这份 JSON 并把文档标成未命名"。
struct SceneTemplateInfo
{
    const char* id = "";
    const char* label = "";
    const char* hint = "";
};

const std::vector<SceneTemplateInfo>& sceneTemplateCatalog();
bool isKnownSceneTemplate(const std::string& id);
const SceneTemplateInfo* findSceneTemplate(const std::string& id);

// 相对仓库根的模板路径，例如 tools/scenes/templates/blank.scene.json
std::string sceneTemplateRelativePath(const std::string& id);

// B8 生成器（--write-scene-templates）：用引擎自己的场景 API 摆出五套模板，
// captureDescription() 之后写盘。这样模板永远是"引擎能载入的样子"，
// 不需要手写组件记录格式，也让缩略图与 JSON 出自同一条路径。
// 返回写成功的模板数；error 只在整体失败时填写。
int writeSceneTemplates(Scene& scene, const std::string& directory, std::string& error);

// B8：按 id 把模板摆进一个已存在的场景（编辑器"从模板新建"用这个）。
bool buildSceneFromTemplate(Scene& scene, const std::string& id, std::string& error);

} // namespace editor