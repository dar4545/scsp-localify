<div align="center">

# SCSP-localify

简体中文 | [English](readme_EN.md)

偶像大师 闪耀色彩 棱镜之歌 **DMM 版** 本地化插件。

**注意：使用外部插件属于违反游戏条款的行为。若使用插件后账号被封禁，造成的后果由用户自行承担。**

</div>



# 使用说明：

- 将插件本体解压到游戏安装目录内即可 (`version.dll` 和 `imasscprism.exe` 在同一级目录)
- 启动游戏后看见控制台（需打开`enableConsole` ）即安装成功



# 功能列表

- dump 文本
- 汉化、替换字体
- 解锁帧数
- 切换窗口不暂停
- Free Camera 自由视角
- Live MV 相关 **(在 GUI 中修改)**
  - 自由选择服装，可以穿别人的衣服
  - 允许相同偶像登场
  - 手动编辑登场偶像，可以选择未解锁偶像
- 角色身体参数实时修改，可修改 身高、头部、胸部、手臂、手掌 大小 **(在 GUI 中修改)**
- 实时查看并覆盖场景光照 **(在 GUI 中修改)**
- [用 Blender 离线编辑网格，启动游戏时自动加载](docs/blender-model-replacement.md)（实验功能）
- 运行时模型贴图提取和替换
- 身体姿势数据复制
- Photo Studio 内容解锁
- Runway 动作覆盖（包含未解锁内容）



# 配置说明

- 配置项位于 `scsp-config.json` 文件中

| 配置项                     | 类型                                     | 默认值                                 | 说明                                                 |
| -------------------------- | ---------------------------------------- | -------------------------------------- | ---------------------------------------------------- |
| enableConsole              | Bool                                     | `true`                                 | 是否开启控制台                                       |
| showStartCommand           | Bool                                     | `false`                                | 是否显示游戏启动参数<br>*注意：启动参数中包含个人信息token* |
| enableVSync                | Bool                                     | `false`                                | 是否启用垂直同步                                     |
| maxFps                     | Int                                      | `60`                                   | 最大帧数<br>当启用 `enableVSync` 时，此项配置失效    |
| 3DResolutionScale          | Float                                    | `1.0`                                  | 3D 渲染分辨率倍率                                    |
| localifyBasePath           | String                                   | `scsp_localify`                        | 本地化文件目录                                       |
| modelOverridePath          | String                                   | `ModelExports`                         | [模型替换目录](docs/blender-model-replacement.md)，可用绝对路径或相对游戏目录的路径。启动时递归读取各模型目录中的 `metadata.json` |
| hotKey                     | String (Char)                            | `u`                                    | 按下 `Ctrl` + 此项配置的热键，**打开插件 GUI**       |
| dumpUntransLyrics          | Bool                                     | `false`                                | dump 未翻译的歌词                                    |
| dumpUntransLocal2          | Bool                                     | `false`                                | dump 未翻译的文本                                    |
| autoDumpAllJson            | Bool                                     | `false`                                | dump 所有游戏加载的 JSON                             |
| ~~extraAssetBundlePaths~~  | ~~String[]~~                             | ~~`["scsp_localify/scsp-bundle"]`~~    | ~~自定义数据包路径~~<br> **此设置已过时** <br>使用 `asset_bundle_path::asset_path` 格式对具体要使用的资源进行指定。      |
| customFontPath             | String                                   | `scsp_localify/scsp-bundle::assets/font/sbtphumminge-regular.ttf` | 自定义数据包中字体路径<br>用于替换游戏内置字体       |
| blockOutOfFocus            | Bool                                     | `true`                                 | 拦截窗口失焦事件<br>切换到其它窗口后不会触发游戏暂停 |
| baseFreeCamera             | [BaseFreeCamera](#BaseFreeCamera) Object | [BaseFreeCamera](#BaseFreeCamera)      | 自由视角配置                                         |
| unlockPIdolAndSCharaEvents | Bool                                     | `false`                                | 解锁 `角色` - `一览` 中的P卡和S卡事件                |
| unlockPhotoStudio          | Bool                                     | `false`                                | 解锁 Photo Studio 中的内容                          |
| startResolution            | [Resolution](#Resolution) Object         | [Resolution](#Resolution)              | 启动游戏初始分辨率                                   |



### BaseFreeCamera

| 配置项     | 类型  | 默认值  | 说明               |
| ---------- | ----- | ------- | ------------------ |
| enable     | Bool  | `false` | 启用自由视角       |
| enableCameraOffset | Bool  | `false` | 启用镜头偏移模式（与 enable 互斥） |
| moveStep   | Float | `50`    | 摄像机移动速度     |
| mouseSpeed | Float | `35`    | 鼠标移动视角灵敏度 |



### Resolution

| 配置项 | 类型 | 默认值  | 说明     |
| ------ | ---- | ------- | -------- |
| w      | Int  | `1280`  | 窗口宽度 |
| h      | Int  | `720`   | 窗口高度 |
| isFull | Bool | `false` | 是否全屏 |



# 自由视角说明 (Free Camera)

- 将 `scsp-config.json` 中 `baseFreeCamera` - `enable` 设置为 `true` 即可。
- 生效范围：所有 3D 场景。包括但不限于主页、故事、Live
> 由于游戏v2.6.1的引擎升级，自由视角目前仍存在尚未完全修复的BUG



## 启动时加载相机数据

在 GUI 中点击对应区域的 `Export to clipboard`，将剪贴板内容原样保存为 UTF-8 JSON 文件，放在 `imasscprism.exe` 所在目录：

- `Save Camera State` → `scsp-camera-states.json`
- `Camera Motion Slots` → `scsp-camera-motions.json`

每个文件都是导出的 JSON 数组，无需额外包装，也无需修改 `scsp-config.json`。启动时会恢复槽位名称、状态和动作信息；点击状态槽位或动作的 `Load` 后才会应用。文件不存在时保留初始空槽位，空数组 `[]` 表示不保留槽位。文件无效时在控制台记录错误，该文件不会被部分导入。运行中的配置重载不会覆盖槽位，修改后需重新导出保存。

动作槽位的 `Capture` 在等待录制或录制中显示为 `Stop Capture`；`Load` 在等待播放、播放中或保持最后一帧时显示为 `Unload`。

## 自由视角操作方法

> 下述为默认按键，具体按键可以通过配置文件进行自定义

- 移动: `W`, `S`, `A`, `D`
- 上移: `Space` （插件v1.3.6开始分发的配置文件中重载为 `Alt`），下移: `Ctrl`
- 摄像头复位: `R`

- 视角转动: 
  - 键盘: `↑`, `↓`, `←`, `→`
  - 鼠标: 
    - 按 ` 键（数字键最左边，TAB 键上方）切换
    - 或者**按住**鼠标右键
- 调整视场角 (FOV)
  - 键盘: `Q`, `E`
  - 或者鼠标滚轮（仅当游戏窗口处于焦点且光标位于游戏窗口内时生效）


 ### 自由视角按键设置

- 所有配置项同样位于 `scsp-config.json` 文件中
- 由于游戏v2.9.0更新了键盘操作，该插件既往默认的自由视角上移按键 `Space` 从插件v1.3.6开始分发的配置文件中修改为 `Alt`，但若配置文件没有修改，默认仍保持 `Space` 不变

| 配置项                       | 默认值                     |
| --------------------------- | ------------------------- |
| key_w_camera_forward        | `W`                       |
| key_s_camera_back           | `S`                       |
| key_a_camera_left           | `A`                       |
| key_d_camera_right          | `D`                       |
| key_ctrl_camera_down        | `17` (ctrl)               |
| key_space_camera_up         | `18` (alt)                |
| key_up_cameralookat_up      | `38` (↑)                  |
| key_down_cameralookat_down  | `40` (↓)                  |
| key_left_cameralookat_left  | `37` (←)                  |
| key_right_cameralookat_right| `39` (→)                  |
| key_q_camera_fov_increase   | `Q`                       |
| key_e_camera_fov_decrease   | `E`                       |
| key_r_camera_reset          | `R`                       |
| key_192_camera_mouseMove    | `192` (`` ` ``, backtick) |


JSON值说明：对于按键设置接受以下两种类型的值：
- `char[1]` 单字节字符串，即用双引号包绕的单个字母或数字，表示相应的按键，如 `"W"` 表示W键
- `int` 整数数值，直接绑定到相应的 windows virtual key，可参考 https://learn.microsoft.com/zh-cn/windows/win32/inputdev/virtual-key-codes


 # Live MV 功能说明

- 在开启 `Save & Replace costume changes` 选项后打开后可以记录所有服装变化，打开游戏内的试用按钮后也可以记录未解锁的服装，或在DressOrder界面中选择私服，并在MV播放时自动应用所记录的服装信息；在子窗口 "Saved Costume Data" 中可以通过 `Delete` 按钮移除不需要的记录以取消
- 在开启 `Save & Replace costume changes` 后再开启 `Override MV unit idols` 选项，在 "Override MvUnit Idols" 子窗口中通过 `Slot X` 按钮进行保存上一次修改时的服装信息，不同槽位可以记录同一个偶像以实现相同偶像登场并使用不同服装，无记录的位置将继承当前编队中的原始信息
- "Override MvUnit Idols" 子窗口中可以通过点击数据直接编辑JSON数据进行手动修改（备注：当直接编辑`CharaId`时，建议使用`1`（默认）作为`HairId`的值以避免游戏卡住）


# Magica Cloth 相关设置

所有相关设置均可在游戏中通过GUI进行修改，以下在 `scsp-config.json` 配置文件中的值只影响初始化。

具体属性说明可参考官方文档：https://magicasoft.jp/mc2_about/

| 配置项                               | 默认值及说明                   |
| ----------------------------------- | ---------------------------- |
| magicacloth_override                | `true`                       |
| magicacloth_inertia_min †           | `1.0f`                       |
| magicacloth_inertia_max †           | `1.0f`                       |
| magicacloth_radius_min †            | `0.002f`                     |
| magicacloth_radius_max †            | `0.09f`                      |
| magicacloth_damping                 | `0.01f`                      |
| magicacloth_movementSpeedLimit      | `10.0f`                      |
| magicacloth_rotationSpeedLimit      | `1440.0f`                    |
| magicacloth_localMovementSpeedLimit | `10.0f`                      |
| magicacloth_localRotationSpeedLimit | `1440.0f`                    |
| magicacloth_particleSpeedLimit      | `40.0f`                      |
| magicacloth_limitAngle              | `90.0f`                      |
| magicacloth_springLimitDistance     | `0.5f`                       |
| magicacloth_springNoise             | `0.1f`                       |

† 此处`Inertia`和`Radius`属性来自`MagicaClothController`


# 光照工具 (Lighting tools)

在插件 GUI 中勾选 `Lighting tools` 打开 `Lighting` 窗口。首次勾选前不会改动游戏内任何数据。关闭面板、重新进入或切换 MV 都会保留锁定值。个人光按舞台站位重新绑定。手动解除锁定或退出游戏后，覆盖才会停止。

场景光源表也会列出父对象未激活的 Unity 光源，并标为 `inactive`。MV 中的 `Stage light effects` 会列出可识别的聚光灯光束与激光等渲染或粒子效果。其锁定和开关与后处理面板共用，通过 `Copy current effects` 保存。

| 分组 | 显示与可覆盖的内容 |
| ---- | ------------------ |
| Lights | 场景光源表格始终显示，下方默认显示共用的平行光设置。选择表格中的一行会在同一区域打开该光源的编辑器，点击 `Shared directional settings` 可返回共用设置。单个光源已锁定的属性优先于共用设置。可单独锁定颜色或强度，也可将强度设为游戏值的 0–1 倍。平行光和聚光灯可调整方向或跟随相机，点光源和聚光灯可调整位置及范围。 |
| Character shading | `Face follows light direction` / `Hair follows light direction`。脸部与身体使用同一个着色器，但脸部（以及大多数头发）材质默认关闭了光照方向项（`_ShadeOn = 0`），因此逆光时不会进入暗部色。勾选后与身体一样随光照方向明暗变化。`[n]` 为当前场景角色上找到的此类材质数量。 |
| Character lighting | 游戏全局的卡通明暗与边缘光参数（`_DiffuseBorder`、`_DiffuseBlur`、`_Rim*`）。 |
| Character self-shadow | 角色自阴影设置，包含场景 Volume 与渲染器默认值（开关、阴影方向来源、角度、范围、bias）。 |
| Light direction constraint | 部分场景用于重定向光源的组件偏移。`[0]` 表示当前场景没有该组件。 |
| Personal light | 可为所有角色设置统一颜色，也可按舞台站位单独锁定颜色。 |
| Ambient | 只读。 |

在 `Copy current lighting` 旁选择十个槽位之一。复制会保存列表中的光源、共用设置和各站位的个人光。`Paste lighting` 保留已锁定的设置，只补充未锁定的值。先按层级路径和类型匹配，再按唯一的名称和类型匹配。存在歧义时跳过，仅在普通 3D MV 中创建缺失光源的替代对象。`Unlock all` 会恢复仍存在的原光源并移除替代光源。

数值在每个相机渲染前写入，因此不会被游戏的 Timeline 覆盖。若窗口提示 `Render callback inactive`，说明游戏版本改动了被 hook 的方法，光源覆盖可能闪烁。

# 后处理与角色显示

`Copy current effects` 使用独立的十个槽位，保存当前生效或已锁定的效果及可编辑的配置参数。`Paste effects` 跳过已锁定的行。切换 MV 后，锁定的效果会自动重新匹配来源。缺少资源时会保留卡片，等待来源恢复。仅在普通 3D MV 中通过支持的数值和颜色参数重建缺失的 URP 配置。离开 MV 时会移除临时替代对象，保留锁定值。其他模式仍可编辑已有的光源与效果。纹理、曲线、旧版后处理配置、粒子、相框及舞台对象仍依赖游戏中的原始资源。粘贴后可查看部分还原和跳过的数量。解除行锁定即可移除对应覆盖。

两个面板均使用 MV 舞台 ID 标记已保存的槽位，重名时依次追加 `_0`、`_1` 等后缀。切换场景不会清空槽位，重启游戏后清空。

勾选 `Never hide character on stage` 可使 3D MV 中正在演出的角色保持激活。取消勾选后恢复游戏最近请求的状态。着色器淡出和动画仍由游戏控制。


# 如何汉化

- 将 dumps 目录内的 Json 文件汉化后，放进 `scsp_localify` 目录即可。
- 汉化仓库：[SCSPTranslationData](https://github.com/ShinyGroup/SCSPTranslationData) 欢迎各位贡献自己的翻译~



## 自行 dump 原文
- 游戏内的 UI 文本大致可以分为三类。

  - 1、通过游戏内的 `Localify` 接口加载

  - 2、不通过 `Localify`接口加载

  - 3、直接通过 Json 加载（这部分不止文本，还有其它诸如镜头数据、人物动作等，插件也支持替换。）

  

- 第一类对应 `localify.json`

- 第二类对应 `local2.json` 和 ` lyrics.json`

- 除此之外的文件都对应第三类

- （UI 文本一部分走 `Localify`，一部分不走，很奇怪。）



### 故事和部分 UI 文本 dump
登录游戏后，进入故事阅读界面，按下 `ctrl` + `u`，会弹出控制窗口，勾选 `Waiting Extract Text`，然后点击任意故事标题，之后会自动 dump 故事文本和 `localify.json`



### 歌词和另一部分 UI 文本 dump
将 `scsp-config.json` 内 `dumpUntransLyrics` 和 `dumpUntransLocal2` 设置为 `true`，然后打开游戏。插件会实时将未翻译的部分 dump 到 Json 中。


# 运行时模型贴图提取和替换

- 提取：在GUI中勾选 `Extract assets of：` 以及相应的筛选器后，会在程序目录的 `TextureDump` 文件夹下分类存放提取的纹理。
- 替换：在程序的 `scsp_localify\textures` 文件夹内放置与提取得到的纹理相同名称的图片会自动在启动时加载并替换。


# 身体姿势数据复制
一个简单的使用介绍：https://github.com/chinosk6/scsp-localify/discussions/101


# 如何编译
- 安装 `conan 2`、`cmake`
- 运行 `generate.bat` 获取依赖包
- 通过 `build/ImasSCSP-localify.sln` 使用 `Visual Studio 2022` 进行编译

## 预处理器命令 `__SAFETYHOOK`

### 什么是`safetyhook`以及为什么要使用
`safetyhook`相比默认的`minhook`在插入hook时有更高的成功率。

如果插件因为`MH_ERROR_MEMORY_ALLOC`而无法成功插入hook，就可以尝试`safetyhook`。

## 如何编译并使用`safetyhook`
- 在 `deps/safetyhook` 路径下运行 `cmake . -B build -G "Visual Studio 17 2022"` 初始化safetyhook工程（需要手动创建`build`文件夹）
- 在Release模式下编译 `deps/safetyhook/build/safetyhook.sln`
- 在当前工程中添加引用
    - C/C++ - General | Additional Include Directories: `..\deps\safetyhook\include`
    - Linker - General | Additional Library Directories: `..\deps\safetyhook\build\Release`, `..\deps\safetyhook\build\_deps\zydis-build\Release`
    - Linker - Input | Additional Dependencies: `Zydis.lib`, `safetyhook.lib`
- 在 C/C++ - Preprocessor | Preprocessor Definitions 下添加: `__SAFETYHOOK`
