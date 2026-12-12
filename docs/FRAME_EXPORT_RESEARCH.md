# 逐帧导出的画面与物理同步调研

基线为 Wuwa Poser v0.3.1（90760d0）。核对范围包括仓库源码、本机编译参考程序集的公开元数据、Epic UE 4.26 和 4.27 分支以及两个离线实验。未启动游戏。上游引擎用于解释时序，不能据此认定《鸣潮》采用相同版本、开放相同功能或保留相同调用顺序。

**建议先验证库洛截图回调能否稳定取得指定姿态，再验证演员物理能否只推进一次。** 第一版以固定或 VMD 镜头、身体和表情为范围。自带骨链可以单独做固定步长。默认的原生 Kawaii 物理需要另一项验证。即使角色通过，世界、风、粒子、曝光、运动模糊和时域抗锯齿仍可能随实际等待时长变化。

## 当前确认信号能证明什么

| 位置 | 已有行为 | 仍缺的证据 |
|---|---|---|
| [时间轴](../playback/player_transport.h#L88) | 可停在起点，普通 step 每次移动 1/30 秒 | 导出按整数帧号 n 取 t = n/F，60 FPS 不能用普通 step |
| [控制应答](../runtime/owned_mmd/native/scene_playback.h#L215) | 接受命令后登记序号，同一引擎帧只推进一次时间轴 | 序号只证明命令处理结果 |
| [角色发布](../runtime/owned_mmd/native/scene_playback.h#L285) 与 [原生输入](../playback/native_physics_actor.h#L175) | 原生路径发布采样时间，动画求值时另行消费。直写路径在角色回调里生成姿态 | 需要把实际消费的帧号带到最终骨姿发布，不能假设固定相差一帧 |
| [镜头](../runtime/game_integration/unified_player_features.h#L403) 与 [启动检查](../runtime/owned_mmd/native/scene_playback.h#L597) | 镜头单独读取已发布状态。启动检查统计每位演员是否曾更新、镜头是否曾应用 | 多个累计计数非零，仍可能来自不同目标帧。表情也要确认实际生效 |
| [录屏](../desktop/WWPoser/Services/RecordingService.cs#L145) | FFmpeg gfxcapture 采集窗口，按恒定帧率输出，首帧确认来自编码器进度 | 采集时间、编码帧数和内容身份是三件事 |

UE4 的[渲染线程可能落后游戏线程](https://dev.epicgames.com/documentation/en-us/unreal-engine/threaded-rendering?application_version=4.27)。[WGC 时间戳](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.direct3d11captureframe.systemrelativetime)表示合成器处理画面的时间。[FFmpeg 的 gfxcapture](https://ffmpeg.org/ffmpeg-filters.html#gfxcapture)只限制最高采集频率，静止画面甚至可能没有新帧。固定睡眠、等两次 Present、等待新时间戳或检查整图哈希均不足以确认内容。连续两帧完全静止也可能是正确结果。

## 画面同步

### 优先验证游戏自带截图

只读检查本机 `local/owned_mmd_references/UnrealEngine.dll` 的公开类型和签名，发现以下候选接口。公开元数据无法验证实际实现、线程、可用性和吞吐。

- `UKuroGameScreenshotBPLibrary.PrepareTakeScreenshot` 返回 `UGameScreenshotTask`，参数包含区域、尺寸、SaveFile 与倍率。
- `TakeScreenshot()` 返回布尔值。原始像素事件 `OnTakeScreenshotCapturedDelegate` 传回宽、高和按引用传递的 `TArray<FColor>`，没有自定义帧号。另有压缩事件和 Reset。先测普通尺寸与关闭自动保存，核对 UI、色序、行方向、裁剪和文件副作用。
- 上游 [FViewport::Draw](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/UnrealClient.cpp#L1615-L1625) 在视口绘制后处理截图。[ProcessScreenShots](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/GameViewportClient.cpp#L1838-L1945) 有带 UI 和视口两条路径，广播后才重置请求。因此先验证回调归属，避免在回调内部直接发下一次请求。

第一版每次只允许一张未完成的截图。用 `(session, export, n)` 标识样本，用独立的请求代次识别取消与重试。绑定本次任务，保留其生命周期。收到回调立即复制有效像素到预留缓冲，然后异步写出。若底层事件是全局广播，闭包里的编号只能表示请求意图，无法自行排除其他截图或迟到事件。实测归属不明确时终止这一轮，先确认旧请求排空再开始新任务。

### 每帧执行顺序

1. 在工作线程预留一个输出槽。导出使用独立时钟，禁用循环与自动结束。以半开区间 [0,D) 计算输出数量 ceil(D × F)，按有理数处理边界。只在采样时换算秒。
2. 固定目标 n，为所有启用的演员、脸部、目线、物理和镜头发布同一个不可变样本。记录每个阶段实际消费的样本号和引擎帧。原生输入可能较晚才生效，允许不同阶段跨引擎帧完成，期间保持已经完成的状态。
3. 确认所有演员的最终姿态和可选轨道都属于 n，镜头实际应用了 n，且这些状态共同覆盖一次后续视口绘制。跟随镜头依赖实时位置，第一轮用固定或 VMD 镜头。截图期间保持 n，重复回调只复用结果，不再积分。
4. 像素回调返回并校验尺寸、任务归属和代次后，把自有缓冲交给有界队列，才允许 n+1。编码可以滞后。不能在游戏线程、渲染线程或持有发布锁时同步等待回调。队列满时暂停发放新样本。超时不补上一帧，不推进物理。
5. 收尾核对编号连续、写入完成和编码器退出状态。取消时停止发新请求、隔离过期回调、解绑、恢复，保留已完成帧清单。原生状态不可重建时需从起点预热重放。

### 两条备选路径

在能编译引擎模块的环境，参考 [UE4.26 FFrameGrabber](https://github.com/EpicGames/UnrealEngine/blob/941e4c47bdc1aa5353d334137abcfeae1043783e/Engine/Source/Runtime/MovieSceneCapture/Private/FrameGrabber.cpp#L293-L306) 和 [4.27 的回读流程](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/MovieSceneCapture/Private/FrameGrabber.cpp#L369-L452)。抓帧请求携带编号，目标窗口的后缓冲就绪时关联请求，取回带编号的像素。这里仍需先保证场景数据属于该次绘制。单请求模式先用零回读延迟，依赖后续抓帧才能取回旧像素的流水线可能卡住首帧或尾帧。当前托管引用中有 UFrameGrabberProtocol 类型，未看到等价的公开 CaptureThisFrame 接口。

只能使用 WGC 时，若能在同一次场景绘制中加入可裁掉的帧号和校验码，可逐张解码核验。桌面悬浮窗与场景独立合成，不能提供这个证明。没有可靠标识时，仅提供近似采集，保留现有实时录屏。

## 物理同步

### 自带骨链可以先做固定步长

[直写姿态路径](../runtime/game_integration/unified_player_features.h#L260) 用真实时间推进，控制序号变化会触发 reset。[部件重力](../runtime/game_integration/unified_player_features.h#L213)允许暂停时继续下垂。[骨链求解](../playback/ww_chain_physics.h#L164) 还会在回跳或间隔大于 250 ms 时重建状态。逐帧反复 seek 可能丢掉惯性，保持暂停等截图也可能增加下垂时间。两条路径的启用条件不同。

- 导出单独维护整数物理步 k。先取 120 Hz，60 FPS 每帧两步，30 FPS 每帧四步。首帧先建立初态，按配置预热固定步数再输出 n=0。每个子步按 k/120 采样驱动骨、锚点和碰撞体；输出帧只读取最后一步的结果。子步数由整数调度器直接指定，避免浮点时间相减再向上取整。
- 将求解与重复发布拆开。保持期间复用求解后的局部或组件空间姿态，在当前有效缓冲上重新生成写入计划。不可重复套用上次的增量修正。仅新会话、主动跳转或配置变化重置，顺序导出保留当前位置、上一位置、旋转和锚点历史。
- 自带增强依赖角色骨链覆盖，且[与原生模式互斥](../desktop/WWPoser/Services/PlaybackAssets.cs#L67)。它可验证固定步长，不保证复刻原生发丝和衣物。

### 原生 Kawaii 要证明每步恰好求值一次

[现有逻辑](../playback/native_physics_actor.h#L212)区分动画更新上下文 dt、节点 dt、代理帧与计数器。正 dt 的 Update 和实际模拟完成是不同事件。当前状态里的 delta 也未覆盖所有自然更新。上游 [TickPose](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/Components/SkeletalMeshComponent.cpp#L1207-L1288) 受可见性、暂停、更新频率优化影响，[骨骼求值](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/Components/SkeletalMeshComponent.cpp#L2192-L2220)还可能跳过或插值。[UE 物理子步](https://dev.epicgames.com/documentation/unreal-engine/physics-sub-stepping?application_version=4.27)无法单独证明动画图节点也按同一时钟推进。

本地托管引用存在 `USkeletalMeshComponent.ForceUpdateAnimation(float DeltaTime, bool bNeedsValidRootMotion)`、`bPauseAnims`、`GlobalAnimRateScale`、`bEnableUpdateRateOptimizations`。还可见 Kawaii 的 TargetFramerate、历史位置与风设置，以及独立的 KuroCloth 相关属性。不能从名字推断 TargetFramerate 会固定模拟步长，也不能推断暂停骨骼动画会冻结所有布料。以下是待实测的候选方案。

1. 先选一名演员，在固定镜头下做突然抬臂并停住的短动作。逐样本记录身体输入、各预期活动组的更新与实际求值次数、dt、最终袖口相对前臂的位置。保持目标样本期间检查历史状态和末端位置是否仍变化。
2. 在可控测试环境验证演员级手动更新。先单独测试暂停能否停止自然推进，再确认一次指定 dt 的更新能完成动画求值、骨骼刷新及发布，且不会同一时间再走一次自然更新。初测按 60 Hz 一次一步，30 FPS 每两步取一张。固定输入、倍率、LOD 和预热，先排除风及其他独立模拟。多人时必须逐人确认，不能取总数。
3. 若无法单步但能可靠取得并回放最终姿态，可另做实时烘焙后逐帧重放。需覆盖所有受影响骨骼、表情和根变换，重放时排除二次求解。烘焙继承原采样误差，不能恢复漏采的运动，也不覆盖纯顶点布料。
4. 如果具备独立工程或引擎级离线环境，优先使用[UE 固定时间步捕获策略](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/MovieSceneCapture/Private/MovieSceneCapture.cpp#L828-L858)。每个逻辑 Tick 固定 dt，按 Tick 编号发放抓帧任务。在队列满时于下个 Tick 之前调节生产速度，避免为等回读而多跑世界 Tick。仍需核对[世界时间缩放](https://github.com/EpicGames/UnrealEngine/blob/5efb9d2e4f27197b49733b04a04a72ab624b4827/Engine/Source/Runtime/Engine/Private/LevelTick.cpp#L1355-L1364)和动画实际 dt。本地公开的 UFixedFrameRateCustomTimeStep 是抽象类型。上游源码访问权不能证明发行客户端支持此工作流。全局时钟会影响其他系统，不作为在线客户端的首选。

## 离线实验与实机验收

**骨链实验。** 用 MSVC x64 直接调用仓库的 ww_chain::Step。两骨合成骨架，根固定于运动锚点，子骨初始沿 X 长 10，根沿 Y 作振幅 3、频率 1 Hz 的正弦运动，重力 −300，强度 1，锥角 1 弧度。采样 n=0…120，时间 n/60。对比每个样本额外等待 0 次和 5 次 1/60 秒回调。以下是三种控制参数的对照，未运行游戏或原生 Kawaii。

| 策略 | 两次轨迹的最大末端距离 | 含义 |
|---|---:|---|
| 仅新样本调用求解，使用逻辑时间 | 0 | 等待次数不影响这个输入 |
| 暂停并允许继续下垂，随等待推进时钟 | 1.652914 UE 单位 | 等待会改变结果 |
| 暂停且每个新样本 reset，不继续下垂 | 0 | 两次最大竖向偏移也均为 0，重置丢失了下垂 |

另以 double 计算 `ceil((n/F - (n-1)/F) * 120)`。10 秒里 30、60、120 FPS 分别有 56/300、132/600、388/1200 次比预期多分一个子步。这里改变的是积分分段，区间总时间不变。这是将浮点绝对时间直接接入现有公式的风险，并非线上丢帧统计。

**编码实验。** 使用仓库本机 FFmpeg，向 rawvideo 管道依次送入 600 张含整数编号的 64×32 灰度图。每帧等 20 ms，每 50 帧额外等 120 ms。输入指定 60 FPS，FFV1 无损编码至 MKV，输出 passthrough。实测生产及编码耗时 14.32 秒，文件时长 10.000 秒。解码后编号 0…599 连续，最大时间戳误差 0.334 ms 以内。仅验证编码与生产速度可分离。导出音频按 n/F 和音乐偏移生成，不能复用包含等待时长的实时录屏日志。

**实机验收顺序**

1. 先关物理。用具有已知切换时刻的手势、表情和相机位置各自编码不同图案，并保留连续静止区间。对照实际采样结果检查画面，排除前后错位。加入 0、50、250、500 ms 延迟、取消和超时重试，确认无迟到回调串帧。单人通过后再测双人。
2. 开启单一物理路径。用相同预热步数重复跑三次，在等待期间核对求解次数不增长，比较每步末端相对坐标和骨旋转。先按位置差 0.1 cm、角差 0.1° 作为候选阈值，再根据基线噪声调整。检查进出画面、角色遮挡、镜头切换。另测[渲染历史与预热](https://dev.epicgames.com/documentation/en-us/unreal-engine/image-settings?application_version=4.27)，区分 TAA 拖影和骨姿错位。
3. 测 10 秒 × 60 FPS，要求 600 个连续样本，首尾正确，音视频起点与时长一致。模拟磁盘拥堵、窗口尺寸变化和中断，确认失败可见、无静默补帧，恢复后可开始下一次会话。只有能证明全场景按统一时间推进时才宣称整场景固定步长。
