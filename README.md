<p align="center">
  <img src="ui/logo.png" width="112" alt="wannengya audio">
</p>

<h1 align="center">wannengya audio</h1>

<p align="center">
  把指定 App 的声音低延迟送进 DAW，经过 VST3 处理后，再把宿主混音送回去，<br>
  作为 OBS / 抖音直播伴侣 / 微信可选的「麦克风」。
</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-AGPL--3.0-2f6f4e" alt="AGPL-3.0"></a>
  <a href="https://github.com/shangcheng8/wannengya-audio/releases/latest"><img src="https://img.shields.io/github/v/release/shangcheng8/wannengya-audio?label=download&color=2f6f4e" alt="latest release"></a>
  <img src="https://img.shields.io/badge/macOS-12%2B-555" alt="macOS 12+">
  <img src="https://img.shields.io/badge/universal%20binary-arm64%20%7C%20x86__64-555" alt="universal binary">
</p>

<p align="center">
  <a href="https://www.bilibili.com/video/BV1BT4M69Evq">
    <img src="docs/images/video-cover.jpg" width="600" alt="演示视频：mac 电脑机架跳线再也不愁了">
  </a>
</p>

<p align="center"><sub>▶ 演示视频：<a href="https://www.bilibili.com/video/BV1BT4M69Evq">mac 电脑机架跳线再也不愁了</a>（B 站）</sub></p>

## 1.0.9 使用前须知

- 支持 **44.1 kHz 和 48 kHz**。虚拟声卡只列出这两档，工程使用其他采样率时 Capture 输出静音，Return 保留宿主原声并暂停回传。
- 升级前退出 DAW，驱动、Agent 和插件请整套更新。1.0.9 使用新的共享内存格式，不能与旧版插件或后台混用。
- 每个用户同时可运行一条 Capture 和一条 Return。重复插入的实例显示待命，当前实例释放后由等待中的实例接管。
- 工程按应用标识恢复选择。没有稳定应用标识的进程，需要在重开工程后手动选择。

## 怎么用

四步。第 1 步装一次就好，后面三步都在 DAW 和推流软件里完成。

**1. 装驱动和后台服务**

最快是直接下安装包：到 [Releases](https://github.com/shangcheng8/wannengya-audio/releases/latest)
下载 `.pkg` 双击安装，或者用 `.dmg`。安装过程要输入管理员密码。

> 安装包是本机自签名、没有公证的，macOS 会提示「无法验证开发者」。
> 右键 → 打开，或到「系统设置 → 隐私与安全性」点「仍要打开」即可，不是文件损坏。

想从源码装也行：

```sh
sh scripts/install_driver.sh   # 需要管理员密码，会重启 coreaudiod
sh scripts/install_agent.sh
```

装完 Audio MIDI Setup 里会多出四个**双向**设备，`wannengya 1/2` 到 `7/8`。

**2. 在 DAW 里插 Capture**

插在一条立体声 Bus 或总线轨上。左边选 **App**，直接读该 App 的声音，不用改它的输出设备；
或者改选**虚拟通道**，外部播放器把输出设成同一个 `wannengya X`。两路可以同时开，
插件内部相加，不做限幅（全程 float32）。

<p align="center">
  <img src="docs/images/capture.png" width="560" alt="Capture 插件界面">
</p>

<p align="center"><sub>Capture：选要采集的 App 或虚拟通道；顶部显示后台服务与权限状态，缺权限会直接给出设置路径。</sub></p>

**3. 在 Main 输出插 Return**

选 `wannengya 1/2`，宿主混音就从这对设备送出去。采集通道和回传通道不要选同一对，
插件会检测并拒绝。

<p align="center">
  <img src="docs/images/return.png" width="560" alt="Return 插件界面">
</p>

<p align="center"><sub>Return：选回传通道，界面底部直接提示 OBS 的麦克风该选哪个设备。</sub></p>

**4. OBS 麦克风选 `wannengya 1/2`**

抖音直播伴侣、微信视频号同理，把麦克风或输入设备选成同一个虚拟设备。

整条链路约 8～11 ms，具体数字见下文「延迟」。

## 工作原理

```
伴奏 App ──process tap──▶ 万能鸭 Agent ──共享内存──▶ Capture VST3
                                                        │
人声 ──声卡输入──────────────────▶ Studio One ◀─────────┘
                                        │
                         Return VST3 ──▶ Agent ──▶ wannengya 1/2 ──▶ OBS
```

驱动只做环回，不做 DSP；跨进程的每一段用 64-tap 窗函数 sinc 插值器加 PI 控制稳住
缓冲水位，所以 DAW 的时钟和虚拟设备的时钟不需要一致，采样率不同也能走同一条链路。

## 系统要求

- **macOS 12.0 及以上**，安装包与插件均为通用二进制（Apple Silicon + Intel 同一个包）。
- **应用采集（把单个 App 的声音送进 DAW）需要 macOS 14.2+**：它用的是 CoreAudio
  process tap，这个 API 从 14.2 才有。macOS 12 / 13 上插件里的应用下拉框会置灰并说明原因，
  虚拟通道与 Return 两条链路完全可用。
- 想在 12 / 13 上抓单个 App，只能让它输出到 wannengya 虚拟设备（App 自己支持选输出设备时才可行），
  或者另装 BlackHole / Loopback 这类虚拟声卡中转。

## 构建

需要 macOS 12 以上、Xcode 命令行工具、CMake 3.22 以上（`brew install cmake`）。

```sh
git clone https://github.com/shangcheng8/wannengya-audio.git
cd wannengya-audio
sh scripts/build.sh
```

JUCE 固定为 8.0.15：配置时如果 `third_party/JUCE` 不存在，CMake 会自动下载对应 tag
的源码包并校验 SHA-256；如果你已经放了一份（离线构建），直接放进 `third_party/JUCE`
即可，不会再下载。

`scripts/build.sh` 优先用 `third_party/cmake-3.31.6-macos-universal/`（如果你本地放了），
找不到就用 `PATH` 里的 `cmake`；想指定别的就 `CMAKE=/path/to/cmake sh scripts/build.sh`。

产物：

- `build/agent/wannengya Agent.app`
- `build/WannengyaCapture_artefacts/Release/VST3/wannengya Capture.vst3`
- `build/WannengyaCapture_artefacts/Release/AU/wannengya Capture.component`
- `build/WannengyaReturn_artefacts/Release/VST3/wannengya Return.vst3`
- `build/WannengyaReturn_artefacts/Release/AU/wannengya Return.component`
- `build/drivers/Wannengya.driver`
- `build/wngmon`

构建同时产出 VST3 和 AU：VST3 给 Cubase / Nuendo / Studio One / Reaper / Bitwig，
AU 给 Logic Pro / GarageBand / MainStage（这几个根本不加载 VST）。VST3 会自动复制到
`~/Library/Audio/Plug-Ins/VST3/`，`.component` 会复制到
`~/Library/Audio/Plug-Ins/Components/`。

装好后校验 AU（改了 code 或换了机器都先跑这一步）：

```sh
killall -9 AudioComponentRegistrar 2>/dev/null
auval -v aufx Cap1 Wngy    # wannengya Capture
auval -v aufx Ret1 Wngy    # wannengya Return
```

## 安装

```sh
sh scripts/install_driver.sh   # 需要管理员密码，会重启 coreaudiod
sh scripts/install_agent.sh
```

装好后 Audio MIDI Setup 里是四个**双向**设备：

| 设备 | 用途 |
|---|---|
| `wannengya 1/2` | DAW 混音 → OBS 麦克风（Return 默认） |
| `wannengya 3/4` | 外部播放器 → DAW（Capture 默认） |
| `wannengya 5/6` | 备用 |
| `wannengya 7/8` | 备用 |

Capture 读取虚拟输入需要麦克风权限，直接采集 App 需要「屏幕与系统音频录制」。
只用 Return 输出时无需授予 Agent 这两项录音权限。安装结束时可能会显示授权引导。

## 延迟

一个 128 帧的 IO 周期在 48 kHz 是 2.67 ms。整条链路：

| 段 | 延迟 |
|---|---|
| 驱动 out→in | 1 个 IO 周期 + 64 帧 safety |
| Agent / 插件之间的 ring | 128 帧目标水位，由重采样器维持 |
| App tap | 由 macOS 决定，通常 1 个 IO 周期 |

Return 全链路 = 一个 ring 缓冲（128 帧）+ 一个设备 IO 周期 + 驱动环回：

| 组成 | 128 帧 / 48 kHz |
|---|---|
| Return 插件 → Agent ring | 2.7 ms（由重采样器稳住的 128 帧水位） |
| 虚拟设备输出缓冲 | 2.7 ms |
| 驱动 out→in | 2.7～5.3 ms |

按上表估算约 **8～11 ms**。实际延迟取决于宿主、设备缓冲和调度，启动及切换时还需预缓冲。

## 漂移补偿

DAW 的时钟（声卡晶振）和虚拟设备的时钟独立，实测相差约 5.5 ppm，
不处理的话每小时会有几次掉音。每个跨界链路都带一个 64-tap 窗函数 sinc
插值器，由 PI 控制器把缓冲水位稳在 128 帧：

- 比率为 1.0 且相位对齐时使用逐样本拷贝（bit-exact）
- 补偿范围 ±600 ppm，远大于晶振误差
- 按 ±600 ppm 的补偿上限计算，音高偏移约 1.04 音分
- 离线测试覆盖 120 秒双向漂移，启动预缓冲后检查是否新增欠载和溢出

44.1 kHz 与 48 kHz 之间支持双向转换，48 → 44.1 kHz 使用专门的抗混叠滤波表。

## 测试

```sh
sh tests/run.sh
```

测试无需安装驱动。共享内存测试只使用临时随机名称。

- **驱动环回**：直接调用驱动的 IO 路径，验证 1 个 IO 周期延迟、逐样本一致、
  未写入的设备返回静音、上报的 0 / 64 / 1024。
- **漂移长跑**：±5.5 / ±50 ppm 各跑 120 秒，验证缓冲稳定在目标水位附近。
- **块大小与采样率比**：64 至 4096 帧，覆盖 44.1 和 48 kHz 的四种输入输出组合、不同回调块长、切换和恢复。
- **音质与实例**：验证降采样的通带与阻带，以及多实例互斥、超时接管和旧实例退出。

## 排障：coreaudiod 占满 CPU、宿主打不开

如果重启宿主时 `coreaudiod` 冲到 80–100%，宿主卡在启动音频这一步，先查有没有重复的 HAL 驱动：

```sh
ls /Library/Audio/Plug-Ins/HAL/*.driver
grep -l E60A2918-B0D2-4B3D-9CD4-1697DE168E9E /Library/Audio/Plug-Ins/HAL/*.driver/Contents/Info.plist
```

第二个命令只应命中 `Wannengya.driver`。命中两个就说明有旧实验版本残留在同一目录，它们共用同一个 CFPlugIn factory UUID，所有音频客户端都会报 *More than one bundle with the same factory UUID*，`coreaudiod` 会在每次属性查询时重建插件表，CPU 直接打满。删掉多余的那个，然后：

```sh
sudo killall coreaudiod
```

1.0.6 起安装包会在 preinstall 里按 UUID 清理这类残留，所以正常升级不会再留下第二份。

## 诊断

```sh
build/wngmon          # 一次快照
build/wngmon -w       # 每 0.5 s 刷新
build/wngmon -r tap   # 单个 ring 的原始计数
```

权限引导窗口可以在进程内离屏渲染成 PNG，不需要系统的“屏幕录制”授权，
用它就能检查卡片里的文字有没有被摆到卡片外面：

```sh
"/Applications/wannengya Agent.app/Contents/MacOS/wannengya Agent" \
    --snapshot-permissions /tmp/guide.png
```

`wngreturnsim` 假装自己是 Return 插件：先心跳若干秒，再静默若干秒。用来确认
Agent 只在插件活着时打开虚拟输出，插件退出后不会每两秒反复启停：

```sh
build-release/wngreturnsim 6 6
```

Agent 是单实例的。安装器、插件、登录项可能在同一秒里各拉起一次，只有第一个
拿到锁的进程真正工作；其余进程把“显示授权引导”转给它，然后立刻退出，
不会有两个 worker 抢同一组 ring 和 tap。

## 已知限制

- 驱动只提供 2 声道设备；多声道虚拟设备还没有做。
- App 采集需要 macOS 14.2+（process tap）。
- 发布用的安装包目前是本机自签名 `MacLoopback Dev`，没有 Developer ID 公证，所以
  macOS 会要求用户手动放行；这不影响源码构建，只影响别人安装时的摩擦。
- JUCE 8 是 AGPLv3 / 商业双授权，本项目的许可选择见下一节。

## 许可

本项目以 **GNU Affero 通用公共许可证第 3 版（AGPL-3.0）** 发布，全文见
[LICENSE](LICENSE)。选它的原因是 JUCE 8 的双授权：AGPLv3 或 JUCE 商业许可。

- 你可以自由使用、修改、再分发，条件是按 AGPL-3.0 提供完整对应源码。
- 如果你想把本项目的代码并入闭源产品，需要自行获得
  [JUCE 商业许可](https://juce.com/legal/juce-8-licence)；AGPL-3.0 不允许那样做。
- 第三方组件（VST3 SDK、zlib、libpng、HarfBuzz、SheenBidi 等）各自的许可与声明见
  [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。
- VST is a trademark of Steinberg Media Technologies GmbH。本项目与 Steinberg 无隶属关系。

AGPL-3.0 只授予版权许可，不授予商标许可，详见下面的「商标」。

## 隐私

- 本程序**不发起任何网络连接**，没有遥测、没有账号、没有云端处理。
- 采集到的音频在进程内存和按用户隔离的 POSIX 命名共享内存中流转。进程退出后共享内存对象可能保留至清理或重启。
- 应用采集和虚拟输入分别使用「屏幕与系统音频录制」和「麦克风」权限，可随时在系统设置中撤销。
- 卸载不会重置系统权限。先关闭 DAW，使用 `sh scripts/uninstall.sh --dry-run` 预览，确认范围后使用 `sudo sh scripts/uninstall.sh`。脚本移除系统及各用户安装的本产品组件，调用新版 Agent 清理当前登录用户的新版共享内存。

## 商标

「万能鸭」「wannengya」名称、`ui/logo.png` 图标以及 `com.wannengya.*` 这几个
bundle identifier 不在 AGPL-3.0 的授权范围内。fork 或再分发时请换成自己的名字和
bundle id，不要用它们发布你的修改版。

## 贡献

欢迎 issue 和 PR。提交代码即表示你同意以 AGPL-3.0 授权你的贡献，并且保留你对该贡献的
版权（不要求转让）。如果你希望本项目将来能提供商业许可，请不要提交你无法这样授权的代码。
