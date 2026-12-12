# 鸣潮全场景逐帧输出可行性

调研基线为 WWPoser v0.3.1（90760d0）、本机的六个托管参考程序集和 Epic UE4.27.2 上游源码。目标是即使计算一帧耗时 100 ms，60 FPS 成片里相邻两帧的世界也只前进 16.667 ms。本文评估本地画面，未验证联网世界的复现能力。抓帧、队列和取消流程见[逐帧导出调研](FRAME_EXPORT_RESEARCH.md)。

**第一优先级是验证一次世界更新能否对应一张可识别的图。** 若这一点成立，普通动画和部分材质可直接跟随世界时间，工作量会明显下降。若引擎在等截图时仍会更新多次，单独固定每次更新的时长会使场景快进。

## 逐项评估

难度对应从当前仓库做到稳定顺序导出。低表示采样代码已有，主要改调度。中表示有直接接口，需验证调度及恢复。高表示涉及多个更新阶段或不同资产。极高表示目前未找到能覆盖目标的统一控制接口。所有“编译通过”仅证明本地引用接受相应调用，未证明能获得正确的运行时对象、设置不被覆盖，或最终画面满足要求。

| 系统 | 可改范围和证据 | 主要风险与验证方法 | 难度 |
|---|---|---|---|
| 1. MMD 身体 | 直接改 WWPoser。[编译器](../tools/mmd_body_compile.cpp#L31)生成 60 Hz 动作，[采样器](../playback/vmd_local_clip.h#L103)按秒插值。导出使用整数 n，采样 n/F | 现有 step 为 1/30 秒。原生输入到最终骨姿存在独立阶段，用已知抬手帧核对最终骨位和画面 | 低 |
| 2. 表情、目线、镜头 | [目线](../playback/ww_gaze_profile.h#L17)转为瞳孔形变，[表情](../playback/ww_face_clip.h)按时间采权重，[VMD 镜头](../playback/ww_camera_clip.h#L76)按源关键帧插值 | 用眨眼、眼神切换、硬切三个可识别事件测错帧。跟随镜头另依赖实时位置 | 低至中 |
| 3. 普通骨骼动画 | 选定组件的 bPauseAnims、bEnableUpdateRateOptimizations、ForceUpdateAnimation、AnimPoseTickedThisFrame 均编译通过 | 优先用世界 Tick。单独驱动时可能同时发生自然更新，离屏角色还可能跳过求值。测遮挡前后及最终骨姿发布 | 指定演员中，全场高 |
| 4. Kawaii Physics | 现有[组更新观测](../playback/native_physics_actor.h#L212)可提供部分证据。TargetFramerate 和 OverrideTargetFramerate 可编译 | 未证明目标帧率控制积分次数。区分输入、更新、求解和最终姿态。比较停顿前后袖口相对前臂的位置与历史，不能只比较调用数 | 高 |
| 5. UE4 刚体 | UPhysicsSettings 暴露子步开关、上限和最大时长。动画图 DynamicRigidBody 另有 SimulateMaxSubSteps、MaxDeltaSeconds | 世界刚体与动画刚体需要拆开测。用自由落体和碰撞帧测实际时间，确认当前后端及运行期是否读取参数 | 世界已锁步时中，否则高 |
| 6. 鸣潮定制布料 | 标准衣物挂起与恢复可编译。KuroCloth、PhyCloth、CSClothWind、JacobiChain 可见不同配置 | 标准挂起未必覆盖定制模拟。先识别该角色实际使用的路径，再看保持时布料轮廓是否漂移。骨骼静止不代表顶点静止 | 高至极高 |
| 7. Niagara 粒子 | 库洛提供 SetNiagaraFrameDeltaTime，另有 AdvanceSimulation、SetDesiredAge、SetSeekDelta 和 SetMaterialUseLocalTime，均编译通过 | 先测单个 CPU 发射器，再测 GPU、拖尾和碰撞。比较发射时刻、粒子数量和像素位置，排除额外自然 Tick | 指定 CPU 特效中，全场 GPU 高 |
| 8. 树叶、草地、水面 | 可控制已知材质集合的标量。常规 Time 节点可能直接跟随世界。另见风速、雨滴时间、部分水体交互的 SimulationHz 与 SubSteps | 改风速无法指定波相位。分别取树梢、草、基础水纹和交互涟漪的画面区域，比对相同 n 的特征位置 | 已知材质中，全地图高至极高 |
| 9. TAA、运动模糊 | SetGameCameraCutThisFrame、MotionBlurAmount、MotionBlurTargetFPS 编译通过 | 未确认能保存和恢复渲染历史。首轮关闭模糊，固定预热帧数，硬切时重建历史。每帧标记切镜会破坏时域积累 | 调参低，稳定历史高 |
| 10. 昼夜、天气 | GI 时间读写、昼夜控制、天气过渡、降雨计时分别可见。固定光照值得先试 | 检查 GI 时间是否回弹。用阴影边界验证光照，分别测云、雾、雨和积水。时间单位与过渡曲线尚未核实 | 固定光照中，动态天气高 |

## 最影响方案的四个发现

### 固定时间增量与逐帧放行

本地 UEngine.bUseFixedFrameRate 和 FixedFrameRate 可读写。上游 [UpdateTimeAndHandleMaxTickRate](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/UnrealEngine.cpp#L2147-L2318) 在固定帧率分支中，即使实际计算超时，也可按目标间隔生成逻辑时间。自定义时钟、FApp 固定步长和其他覆盖路径可能改变结果，客户端行为仍须实测。

例如一次截图跨了 6 次世界更新，哪怕每次 dt 都正好是 1/60 秒，该图对应的世界也可能已经前进 0.1 秒。应优先验证按世界 Tick 发放带编号的抓帧请求，允许像素延后返回。队列满时，需要能在下一次模拟前暂停生产，又允许已有渲染任务完成。严禁在渲染回调里阻塞等待自身，或直接把额外 Tick 丢弃后按连续帧编号。

若只能用一次一张的截图任务，须先证明等待期间全场可保持，或证明任务在下一次世界更新前已可靠绑定本次画面且允许后续请求。单纯控制演员时可以复用姿态，这个条件不会自动延伸到整个世界。

### 风、材质与昼夜

上游 [Time 节点](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/Materials/MaterialExpressions.cpp#L4756-L4759) 根据 Ignore Pause 选择两种时间。[默认视图](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Public/SceneView.h#L1536-L1545) 的 RealTime 来自世界的 RealTimeSeconds。它在[世界更新](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/LevelTick.cpp#L1346-L1372)中累加缩放前的输入 dt。只暂停游戏与从引擎入口固定 dt 的覆盖范围不同。应先观察两种世界时间，再决定是否需要逐材质处理。

本机可编译调用 UKuroRenderingRuntimeBPPluginBPLibrary.SetGlobalGITime、AKuroGlobalGI.GetGITime、SetGITime、TickWeatherTransitionData。另有 GlobalWindSpeedWithoutTimeDilation、UKuroWorldRainComponent.PassTime、AKuroSurfaceRipple.RainTimePassed 等独立观测量。名称不能证明实际驱动关系。水球交互的 SimulationHz 只代表该组件，不能推断所有水面使用相同模型。

### 粒子与布料

UKuroEffectLibrary.SetNiagaraFrameDeltaTime 接收组件和 float，返回 bool。须区分它影响一次、持续影响，还是被特效系统覆盖。不要在同一测试里同时启用手动和自动推进。[上游 AdvanceSimulation](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Plugins/FX/Niagara/Source/Niagara/Private/NiagaraSystemInstance.cpp#L924-L945) 在暂停时不推进。[DesiredAge](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Plugins/FX/Niagara/Source/Niagara/Private/NiagaraComponent.cpp#L709-L758) 可能受时间预算限制，设定目标后还需验证实际结果。

UKuroClothDataAsset.SimulationConfig 可见阻尼、刚度等参数。FAnimNode_PhyCloth.MaxDeltaTime 是上限候选，UKuroCSClothWindComponent 暴露 deltaTime 和 substepCount，UJacobiChainComponent 暴露 FixedDeltaTime。这些类型的存在不证明某套衣服启用它们。先用固定机位、关风、突然抬臂并停住的动作，将骨链变化和布料顶点变化分开观察。

### 物理与渲染历史

上游 [PhysX 子步](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/PhysicsEngine/PhysSubstepTasks.cpp#L409-L425) 按实际输入和上限计算步数，过大的时间增量可能被截断。此设置不能证明动画图或定制布料也在使用同一步长。参见 [Epic 子步说明](https://dev.epicgames.com/documentation/unreal-engine/physics-sub-stepping?application_version=4.27)。

[TAA](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Renderer/Private/PostProcess/TemporalAA.cpp#L648) 依赖有效历史和镜头切换标识。[运动模糊](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Renderer/Private/SceneVisibility.cpp#L3504-L3539) 还使用世界 dt。相同姿态多渲染几次也可能改变画面。先分别测连续镜头和切镜，固定模拟预热与渲染预热次数。参见 [Epic 影片图像设置](https://dev.epicgames.com/documentation/en-us/unreal-engine/image-settings?application_version=4.27)。

## 第一轮实机验证

在可控的离线测试环境，选一个能同时看到角色衣摆、树梢、水面和阴影的固定机位。使用 10 秒动作，手部、眨眼和镜头提供可辨识的时间点。固定起点和预热。先做一次基准，再让输出端每隔 30 帧停顿 250 ms，另测持续低于 60 FPS 的负载。用独立的单调时钟测真实耗时。

| 顺序 | 要记录什么 | 继续全场景路线的条件 |
|---|---|---|
| 1. 时钟 | 导出 n、引擎帧号、世界 Tick 序号、WorldDeltaSeconds、GameTime 和 RealTime 的相对变化 | 预热后每个样本前进一次 1/60 秒。变慢时不追赶、不漏步。引擎帧号只用于关联，不能代替世界 Tick |
| 2. 抓图 | 每个样本的姿态、镜头、截图请求和像素返回序号，以及画面中的时间指示 | 600 个连续样本，输出 10 秒，三个动作事件对齐。先确认是否串帧，再测吞吐量 |
| 3. 子系统 | 比较相同 n 的袖口位置、粒子轨迹、树梢、水纹、阴影边界及雨滴。记录重复运行的基线误差 | 额外等待不能引入系统性相位漂移。先隔离单项，再逐项重新启用，不用全图哈希作为唯一判据 |
| 4. 恢复 | 主动取消、队列拥堵、截图超时、演员离开视野后返回 | 允许停止，恢复原时间和画面设置，任务结束后无旧回调污染下一轮 |

若时钟测试失败，只能先承诺演员和已接管特效的逐帧输出。若时间正确但抓帧错位，先解决样本与画面关联，调物理参数不会修正错帧。前两项通过后再估算逐资产适配工作量。若需要对每一种环境效果单独改造，目前没有足够证据估算全地图的交付周期。

## 已完成的离线检查

- 对本机六个托管程序集做元数据读取，用 Roslyn 的 /refonly 对上述候选调用做编译检查。覆盖时钟、截图、骨骼、Kawaii、刚体、布料、Niagara、材质、镜头、GI 和天气。仅生成引用程序集，没有执行调用。
- 按 [CharacterRegistry.MorphNames](../desktop/WWPoser/Services/CharacterRegistry.cs#L18) 的网格选择规则和 [gaze::Build](../playback/ww_gaze_profile.h#L17) 的瞳孔通道优先级，检查 82 个角色与皮肤组合及 4 个附加形态。86 个配置均声明支持身体。25 个有左右眼独立通道，60 个有共用通道，爱弥斯机甲形态无对应表情与目线通道。这里只验证静态数据。
- 运行 `tools\tests\run_native_tests.bat unified_transport local_clip camera_diagnostics unified_player_features`，四组通过。覆盖已有时间轴、动作文件、镜头快照及合成姿态测试，未覆盖游戏主循环和 GPU 回读。
