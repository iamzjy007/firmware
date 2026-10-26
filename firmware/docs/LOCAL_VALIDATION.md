# 本地获取、编译与真机验证

本轮稳定性修复位于 `iamzjy007/firmware` 的 `develop` 分支，包括固件、小程序和自动化测试。`main` 保留作对照；`iamzjy007/epdiy` 本轮没有源码改动。

云端编译及自动化测试已经通过，具体记录见 [STABILITY_VALIDATION.md](STABILITY_VALIDATION.md)。首次真机验证仍须在 ESP32-S3-WROOM-1-N16R8 上完成，不能把云端通过视为手机与硬件互操作已通过。

## 1. 获取修复分支

已有本地 firmware 仓库时，先保存本地未提交工作，再执行：

```powershell
git fetch origin
git switch --track origin/develop
```

如果本地已经有 develop，改用：

```powershell
git switch develop
git pull --ff-only origin develop
```

新电脑可以执行：

```powershell
git clone --branch develop https://github.com/iamzjy007/firmware.git
cd firmware
```

下面步骤从仓库根目录执行。首次验证建议备份 SD 卡的 `sdr` 阅读进度/设置目录；新格式书签保留旧文件，但新保存的位置不会自动同步回旧固件的旧格式。

## 2. 准备精确版本依赖

当前 CMake 使用以下布局：

```text
firmware/                         仓库根目录
├── firmware/                    ESP-IDF 工程
├── epdiy/                       本地依赖，不提交到 firmware 仓库
├── diy-esp32s3-epub-reader/
│   └── externals/
│       └── freetype-2.14.1/      本地依赖，不提交到 firmware 仓库
└── epdiy-blufi-uniapp/           HBuilderX 小程序工程
```

目录不存在时可执行：

```powershell
git clone https://github.com/iamzjy007/epdiy.git epdiy
git -C epdiy checkout 42c16127dc5d4bca15e830624f22666ad914575f

New-Item -ItemType Directory -Force diy-esp32s3-epub-reader/externals
git clone --branch VER-2-14-1 --recurse-submodules https://github.com/freetype/freetype.git diy-esp32s3-epub-reader/externals/freetype-2.14.1
```

已有依赖目录不要直接覆盖或 reset。先检查本地改动及版本；本轮云端验证的 FreeType HEAD 为 `526ec5c47b9ebccc4754c85ac0c0cdf7c85a5e9b`。若 epdiy 已放在仓库外，Windows 可手动建立指向现有目录的目录联接；不必重复下载。请勿把云端 `/workspace/...` 的链接复制到 Windows 或提交到 Git。

## 3. 编译并烧录

建议先使用 **ESP-IDF 5.3.5**，与现有 Windows 构建脚本对应；5.4.3 也完成了云端编译。打开对应版本的 ESP-IDF PowerShell，确认 `idf.py --version`，不要混用两个版本的 build 输出。

仓库的 `build_idf.bat` 写死了原开发机的 `D:\program\Espressif` 路径。其他电脑可直接在已激活的 ESP-IDF 终端执行以下步骤，无需更改它：

```powershell
cd firmware
$env:IDF_COMPONENT_MANAGER = "0"
New-Item -ItemType Directory -Force build/stability
$sdkconfig = Join-Path $PWD "build/stability/sdkconfig"
idf.py -B build/stability -DIDF_TARGET=esp32s3 "-DSDKCONFIG=$sdkconfig" build
idf.py -B build/stability -p COM5 flash monitor
```

把 `COM5` 替换为设备端口。单独的 `build/stability/sdkconfig` 会从仓库默认配置生成，避免旧 sdkconfig 掩盖配置变化；保留旧构建目录用于对照。`IDF_COMPONENT_MANAGER=0` 用于本工程已经在本地准备全部组件的构建流程，避免为兼容编译改写跟踪的 lockfile。

烧录前核对目标为 ESP32-S3、16MB Flash、8MB Octal PSRAM；启动日志应确认 PSRAM 成功初始化。此处未要求执行 `erase_flash`。离开串口 monitor 使用 `Ctrl+]`。

Windows 命令在本文件中提供作本地操作指引，本云环境没有 Windows、实体串口或手机，未执行这些硬件步骤。

固件的原生 C 回归脚本使用 GCC、Bash 和 OpenSSL 开发库，建议在 Linux/WSL 中执行 `bash firmware/tools/tests/run_host_checks.sh`。FreeType 默认使用上面的仓库相对目录；放在其他位置时可用 `FREETYPE_SOURCE_DIR` 指定源码根目录，不依赖云端绝对路径。

## 4. 同步验证小程序

用 HBuilderX 打开同一 develop 分支下的 `epdiy-blufi-uniapp`，填写自己的 AppID，执行微信真机预览。固件和小程序应一起更新，避免只验证了其中一端。Node.js 逻辑回归可在仓库根目录执行：

```powershell
cd epdiy-blufi-uniapp
npm test
```

当前仍沿用工程既有的未加密 BluFi 客户端工作流，没有新增完整 DH/AES 协商；安全需求与限制见该目录 README。

## 5. 建议先执行的真机顺序

1. 冷启动确认屏幕、按键、SD 卡和串口无异常。
2. 正常配网：手机成功后不再按设备按键，确认自动收尾并显示结果；在成功后的 120 秒窗口内完成小程序配对。
3. 错密码、AP 消失、手机蓝牙关闭、页面退出、重复连接，确认反馈、取消和重试有效。未成功配网的总期限为 180 秒。
4. 配网正在启动时立即长按退出；连接 AP 时退出；成功通知窗口内退出，检查无死机和高压常亮。
5. 读书后再配网、再阅读，重复切换；EPB 首次验证中长按取消，再打开，确认缓存未损坏。
6. 上传中开书、取消开书等待、上传断连、远端下载超时；确认状态接口可响应、旧文件仍在、下一次操作可恢复。
7. 按 [STABILITY_VALIDATION.md](STABILITY_VALIDATION.md) 的完整矩阵执行 OTA、SD 故障、百轮切换和至少 24 小时混合压力测试。

保存完整启动至异常的串口日志，以及固件 commit、IDF 版本、操作步骤和手机型号。至少比较同场景的内部堆 free/largest、DMA largest、PSRAM 和任务栈 HWM。日志或截图中不要附带 Wi-Fi 密码、设备 token 等凭据。

没有真机日志前，不把静态链接剩余内存当作运行时连续内存余量。确认上述验收通过后，再评估将 develop 合入 main。
