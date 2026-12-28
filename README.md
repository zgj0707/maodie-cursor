# Maodie Cursor（圆头耄耋原生 Windows 动态光标）

基于纯原生 **C++20 + Win32 API** 打造的超轻量「圆头耄耋」桌面光标宠物。零 .NET、零 WebView2，单文件自包含绿色运行（约1.06 MB，零外部运行库依赖，仅支持Windows 10/11 64位），常驻内存约4 MB、显存占用 **0 MiB**。

## 直接下载

- **最新版本页面**：[Releases/latest](https://github.com/zgj0707/maodie-cursor/releases/latest)
- **单文件直链下载**：[MaodieCursor.exe](https://github.com/zgj0707/maodie-cursor/releases/latest/download/MaodieCursor.exe)

下载后双击即可运行，无需安装；若弹出Windows SmartScreen蓝色提示框，点击“更多信息 -> 仍要运行”即可。

## 形象设定（严格对照原视频）

参考来源：Bilibili [BV15puzzVEen（圆头耄耋原视频高清4K）](https://www.bilibili.com/video/BV15puzzVEen/)

| 部位 | 视觉特征 |
| --- | --- |
| 基础毛色 | 浅麦杏姜黄柔和底色（偏沙杏，非艳红大橘） |
| 斑纹分布 | 柔和低对比棕橘虎斑；额头浅 M 纹与眉间浅奶油高光；前腿清晰横纹 |
| 嘴套与胸腹 | 鼓鼓的奶杏嘴套、下巴与白色胡须；胸口柔和奶油底与浅姜黄项圈纹；四爪偏浅奶油色 |
| 头耳轮廓 | 宽圆敦实大圆头与鼓腮帮；中小型三角耳低位贴头平压成**扁平飞机耳**，无粗白外描边 |
| 眼鼻神态 | 偏小警惕暗琥珀圆眼配大黑瞳与高光；柔和豆沙粉鼻头；眼珠实时紧盯小红点移动 |
| 招牌动作 | **圆头哈气**：低姿蹲守防守、耳朵彻底压平、背后外显炸毛毛刺、倒八字眯眼皱眉、血盆大口露出上下四颗长犬牙与小门牙、锯齿爆炸框 **`哈!!`** 与原视频真实猫哈气音效 |

## 已实装功能

- **单文件自包含绿色运行**：约1.06 MB，零外部运行库依赖，仅支持Windows 10/11 64位，删除即可卸载
- **圆脸虎斑耄耋形象**：卡通圆脸虎斑造型、等粗钝头尾巴、实时追踪眼珠，面向屏幕的弓背炸毛双爪拍地哈气与原声哈气音效（内嵌来自`BV15puzzVEen`的0.95s真实猫哈气音频，三连击或控制面板触发）
- **任务栏常驻圆头小猫图标**：左键打开毛玻璃控制面板（内置8种互动动作一键触发），右键弹出原生菜单一键退出；左键双击图标可快速暂停或恢复
- **桌面工程保障**：崩溃/异常自动恢复系统指针、`--guard`守护进程、休眠唤醒与输入钩子看门狗、全屏自动静默、选字半透明避让、单实例唤醒、无痕注册表配置（`HKCU\Software\MaodieCursor`，支持可选便携`preferences.txt`）
- **底层原理文档**：详见 [docs/architecture.md](docs/architecture.md)

## 本地编译与验证

需要 Visual Studio Build Tools（MSVC C++20 工具链与 Windows SDK）：

```powershell
# 编译单文件绿色版 MaodieCursor.exe
powershell -ExecutionPolicy Bypass -File .\build.ps1

# 运行自测（结果输出到 test.log）
.\MaodieCursor.exe --self-test

# 导出多角度与全套动作样图
.\MaodieCursor.exe --render-samples build\samples
```

## 开源协议与致谢

本项目采用 [MIT License](LICENSE) 开源。

技术架构与交互思路致谢以下 MIT 开源项目：

- [SpaceX-Vision/CatCursor](https://github.com/SpaceX-Vision/CatCursor)
- [Nemo-TuTu/CatCursor-Native](https://github.com/Nemo-TuTu/CatCursor-Native)
