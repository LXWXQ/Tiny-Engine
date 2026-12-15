
**已知边界**：

- `motion`（运动模糊）静态机位下是空操作，这一行靠 `--camera-pan 120` 让相机平移（TD-39：它没有静止金标对）。
- `clouds` 依赖 `--cloud-demo`、`godrays` / `sun` 依赖特定机位（太阳要进画面，决策 177），这两类「参数即场景」的行没有独立场景文件。
- 全黑判定用的是抽样均值，只挡「什么都没渲出来」；它不判断效果好看不好看 —— 那由金标（`tools\Golden.ps1`）和人工看负责。
- `--camera` 的 pitch / yaw 单位是**弧度**（`docs/50-validation/cli-reference.md` §3）：上面的固定前缀 `--camera 0,3.6,-14,12,135` 以及 `godrays` / `atmosphere` 两行目前写的是角度（既有 bug，机位不对），要正确取景请照 `sun` / `lake-valley` 两行写弧度（决策 231）。
