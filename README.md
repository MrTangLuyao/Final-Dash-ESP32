<p align="right">
  <a href="./README.en.md"><kbd>English</kbd></a>
</p>

<h1 align="center">Final Dash ESP32</h1>

<p align="center">
  基于 LVGL 的 ESP32 桌面信息仪表盘，适配 ST7789 触摸屏，集成时间、番茄钟、粉丝数（哔哩哔哩/YouTube）、股票、Wi-Fi 设置和流畅动画。
</p>


<p align="center">
  <code>ESP32</code> · <code>LVGL 8.4</code> · <code>ST7789</code> · <code>XPT2046</code> · <code>PlatformIO</code>
</p>

<p align="center">
  <img src="./docs/images/device-welcome.jpg" width="49%" alt="Final Dash ESP32 实机欢迎界面">
  <img src="./docs/images/device-web-setup.jpg" width="49%" alt="Final Dash ESP32 实机局域网设置地址">
</p>

<p align="center">
  <img src="./docs/images/web-settings.png" width="100%" alt="Final Dash ESP32 浏览器设置页面">
</p>

Final Dash ESP32 可以把 **ESP32**-wroom-32e-n4 变成一块小巧的常亮信息屏。你可以用手指左右滑动页面，也可以开启自动轮播；需要专注时，则可进入没有轮播干扰的全屏番茄钟。所有设置既能在触摸屏上完成，也能通过同一局域网中的浏览器配置。

固件针对 320 × 240 横屏设计，使用真实的 LVGL 控件、动画、触摸输入、DMA 绘制缓冲和后台网络任务。

设备界面有意保持为**纯英文**。之前实验性的中文字体和语言切换已经移除，以保证渲染与内存占用稳定；项目文档仍然提供英文和中文两个版本。

## 主要功能

- **横向滑动主页**：Time、Pomodoro、Bilibili、YouTube、Stocks 共用一套 LVGL `tileview`。
- **自动轮播**：按照设定时间自动切页；进入全屏番茄钟后自动暂停。
- **时间页面**：显示时间、可选秒数、日期、UTC 时区；支持 NTP 自动校时和手动设定。
- **番茄钟**：支持专注、短休息、长休息；每个阶段都必须手动开始，开始前可以临时调整时长。
- **粉丝计数**：Bilibili 精确粉丝数，以及接近实时的 YouTube 订阅估算值。
- **股票自选**：支持 A 股、港股和美股代码，可切换红涨绿跌或绿涨红跌。
- **两种设置方式**：可以直接使用触摸屏，也可以打开设备提供的局域网设置网页。
- **主题外观**：深色/浅色模式和 9 种主题色。
- **背面 RGB 状态灯**：显示开机、Wi-Fi 搜索和番茄钟结束状态。
- **内置诊断工具**：屏幕颜色测试、触摸轨迹测试、LED 灯效测试和可选 FPS/CPU 显示。
- **减少 Flash 写入**：番茄钟设置和运行状态只保存在 RAM，不写入 NVS。

## 界面预览

以下截图来自放大显示的原生 LVGL 模拟器。模拟器与实机编译同一份固件 UI 源码，因此控件尺寸和 320 × 240 布局与设备一致。

### 实时信息页面

<table>
  <tr>
    <td width="50%" align="center"><strong>Bilibili 深色模式</strong><br><img src="./docs/images/bilibili-dark.png" alt="Bilibili 深色粉丝页面"></td>
    <td width="50%" align="center"><strong>YouTube</strong><br><img src="./docs/images/youtube.png" alt="YouTube 订阅页面"></td>
  </tr>
  <tr>
    <td width="50%" align="center"><strong>股票</strong><br><img src="./docs/images/stocks.png" alt="股票自选页面"></td>
    <td width="50%" align="center"><strong>时间</strong><br><img src="./docs/images/time.png" alt="时间日期和时区页面"></td>
  </tr>
</table>

右上角铅笔用于直接编辑当前页面，齿轮则打开完整设置。

### 番茄钟

<table>
  <tr>
    <td width="50%" align="center"><strong>等待开始</strong><br><img src="./docs/images/pomodoro-dashboard.png" alt="番茄钟等待开始页面"></td>
    <td width="50%" align="center"><strong>全屏专注模式</strong><br><img src="./docs/images/pomodoro-focus.png" alt="番茄钟全屏专注页面"></td>
  </tr>
</table>

进入番茄钟不会自动开始计时。每次专注或休息阶段都需要手动按下播放键。阶段开始前，`−` 和 `+` 只调整本次时长；开始后，三个按钮会变成停止、暂停/继续和下一阶段。跳过专注阶段也会推进本轮次数，只有停止会把整轮重置。

默认设置为 **专注 25 分钟 / 短休息 5 分钟 / 长休息 15 分钟 / 每 4 次专注进入长休息**。运行时可以修改，但重启后会恢复默认值。

### 外观和导航

<table>
  <tr>
    <td width="50%" align="center"><strong>主题设置</strong><br><img src="./docs/images/theme-settings.png" alt="主题和强调色设置"></td>
    <td width="50%" align="center"><strong>Bilibili 浅色模式</strong><br><img src="./docs/images/bilibili-light.png" alt="Bilibili 浅色粉丝页面"></td>
  </tr>
  <tr>
    <td width="50%" align="center"><strong>设置菜单</strong><br><img src="./docs/images/settings.png" alt="主设置菜单"></td>
    <td width="50%" align="center"><strong>关于</strong><br><img src="./docs/images/about.png" alt="Final Dash ESP32 关于页面"></td>
  </tr>
</table>

## 支持的硬件

本仓库默认配置针对：

- **开发板**：ESP32-2432S0248R-PLUS
- **主控**：ESP32-WROOM-32E N4，4 MB Flash，无 PSRAM
- **屏幕**：ST7789，240 × 320 面板，横屏使用 320 × 240
- **触摸控制器**：XPT2046 电阻触摸屏
- **背面 LED**：低电平点亮的 RGB LED

其他 ESP32 + ST7789 设备也可以移植，但必须根据硬件修改 `platformio.ini` 和 `src/main.cpp` 中的屏幕、触摸、背光和 LED 引脚。

### 引脚表

| 功能 | GPIO | 说明 |
| --- | ---: | --- |
| TFT SCLK | 14 | SPI 时钟 |
| TFT MOSI | 13 | 屏幕数据 |
| TFT MISO | 12 | 屏幕 SPI 输入 |
| TFT CS | 15 | 屏幕片选 |
| TFT DC | 2 | 数据/命令 |
| TFT Reset | -1 | 与开发板复位相连 |
| 背光 | 21 | `HIGH` 打开背光 |
| 触摸 IRQ | 36 | 低电平中断 |
| 触摸 MISO | 39 | 软件模拟触摸总线 |
| 触摸 MOSI | 32 | 软件模拟触摸总线 |
| 触摸 CS | 33 | 触摸片选 |
| 触摸 CLK | 25 | 触摸时钟 |
| RGB 红色 | 22 | 低电平点亮 |
| RGB 绿色 | 17 | 低电平点亮 |
| RGB 蓝色 | 16 | 低电平点亮 |

> 部分产品手册中的 RGB 颜色标注与实际板子不一致。上表来自实机测试。三个 LED 引脚全部设为 `HIGH` 可以安全熄灯。

## 编译和烧录

### 准备工作

- macOS、Linux 或 Windows
- [PlatformIO](https://platformio.org/) Core，或 VS Code 的 PlatformIO 扩展
- 可以传输数据的 USB 线
- 已连接电脑的 ESP32 开发板

### 命令行方式

```bash
git clone https://github.com/MrTangLuyao/Final-Dash-ESP32.git
cd Final-Dash-ESP32
pio run
```

烧录时，将示例串口替换为你电脑上的实际端口：

```bash
pio run -t upload --upload-port /dev/cu.usbserial-110
```

常见端口名称：macOS 为 `/dev/cu.usbserial-*`，Linux 为 `/dev/ttyUSB*`，Windows 为 `COM3` 一类名称。本项目使用较保守的 **115200 baud** 上传速度，因为这块板在更高速度下可能不稳定。

项目使用 `huge_app.csv` 分区，应用程序约有 3 MB Flash 空间。典型 Release 编译大约占用 **46% 应用 Flash** 和 **16% 静态 RAM**。

## 第一次开机

1. 背面 LED 亮绿灯 5 秒。
2. 如果没有可用的已保存网络，设备会打开 Wi-Fi 扫描页面。
3. 选择网络，并使用屏幕键盘输入密码。
4. 选择一种设置方法：
   - **Setup with other devices**：在同一 Wi-Fi 下，用电脑或手机打开设备显示的网址。
   - **Manual setup**：直接在设备上选择页面和数据来源。
5. 至少启用一个主页，然后完成向导。

Wi-Fi、页面开关、账号、刷新间隔、时间、股票和主题会保存到 NVS。番茄钟设置和运行状态有意只保存在 RAM 中。

## 设置说明

### 管理页面和数据来源

打开 **Settings → Manage** 可以显示、隐藏或编辑：

- Time
- Pomodoro
- Bilibili
- YouTube
- Stocks

至少要保留一个主页。抖音和小红书没有稳定、公开、精确的个人粉丝接口，因此没有加入可配置页面。

### 时间与 NTP

- 默认开启自动校时
- 主服务器：`pool.ntp.org`
- 备用服务器：Cloudflare Time 和 NTP Pool
- 默认时区：UTC+8
- 时区范围：UTC−12 到 UTC+14，每次调整 30 分钟
- 可以选择显示秒和日期
- 关闭自动校时后可以手动设置日期与时间

### 股票代码

多个代码可以使用逗号或空格分隔。

| 市场 | 示例 |
| --- | --- |
| 上海 | `sh600519`、`600519`、`sh000001` |
| 深圳 | `sz000001`、`300750`、`sz399006` |
| 北京 | `bj830799`、`830799` |
| 港股 | `hk00700` |
| 美股 | `usAAPL`、`usTSLA` |

6 位 A 股代码会自动判断市场。指数建议明确写出市场前缀。

### 刷新与轮播

- 粉丝数默认每 30 秒刷新
- 股票默认每 15 秒刷新
- NTP 默认每 60 分钟同步
- 自动轮播默认每页停留 10 秒
- 全屏番茄钟打开时暂停轮播

### 局域网设置网页

网页采用类似小型路由器管理后台的响应式布局，覆盖主页开关、Bilibili/YouTube 账号、股票代码、时间与 NTP、番茄钟时长、刷新间隔、轮播、主题、强调色和运行时性能显示。

## RGB 灯效

| 事件 | 效果 |
| --- | --- |
| 开机 | 绿灯常亮 5 秒，然后熄灭 |
| Wi-Fi 扫描 | 红、绿、蓝每 250 ms 轮换 |
| 番茄钟阶段结束 | 三路同时闪烁，直到开始下一阶段或退出专注模式 |

可以在 **Settings → Developer → LED Test** 中重新播放这些灯效。离开测试页面一定会熄灯。

## Developer 诊断工具

这些工具只在运行时工作，不写入 Flash：

- **Show FPS / CPU**：在右下角显示渲染性能。
- **Screen Test**：显示红、绿、蓝、青、品红、黄、白、黑 8 个色块。
- **Touch Screen Test**：显示映射后的 X/Y 坐标，并循环复用固定的 48 个轨迹点，用于检查死区或偏移。
- **LED Test**：预览并驱动三种 RGB 灯效。

## 实现方式

- LVGL 负责界面、切页动画、键盘、列表、主题和控件。
- TFT_eSPI 只作为 ST7789 的底层输出后端。
- 两块支持 DMA 的绘制缓冲让 LVGL 渲染下一块区域时，SPI 同时发送上一块图像。
- 网络请求在 Core 0 的一个常驻 FreeRTOS 任务中运行，界面留在 Core 1。
- Wi-Fi 扫描会等待正在进行的 TLS 请求结束，避免无线栈和堆内存竞争。
- 主页数组容量包含全部平台以及 Time、Pomodoro、Stocks，避免页面数量增加后越界。
- 每个屏幕拥有自己的子控件，退出页面时由 LVGL 一次释放整棵对象树。

## 数据来源与限制

- **Bilibili**：公开关系统计接口，返回精确粉丝数。
- **YouTube**：SocialCounts 接口，返回接近实时的订阅估算值。
- **股票**：腾讯行情接口，不需要 API Key。
- **抖音 / 小红书**：没有稳定的公开精确粉丝接口，因此未加入。

公开接口可能发生变化、限制请求频率或临时不可用。如果服务开始拒绝频繁请求，请适当提高刷新间隔。

## 可选串口诊断

正常使用不需要打开串口。如果设备出现黑屏、反复重启或页面异常，可以临时查看只读诊断输出：

```bash
pio device monitor --port /dev/cu.usbserial-110 --baud 115200
```

将端口替换成你的实际设备。输出包含启动时的主页数量、当前轮播页面和最大连续堆；这些内容只通过 USB 串口发送，**不会写入 Flash**。按 `Ctrl+C` 退出。

## 项目结构

```text
Final-Dash-ESP32/
├── .github/workflows/build.yml   # GitHub Actions 固件编译
├── docs/images/                  # README 截图
├── src/main.cpp                  # 固件、UI、网络、设置和测试工具
├── platformio.ini                # 开发板、依赖、引脚和 LVGL 配置
├── README.md                     # 简体中文文档（GitHub 默认）
└── README.en.md                  # 英文文档
```

## 致谢

Final Dash ESP32 由 **Louie** 制作，基于 **LVGL 8.4.0**，同时使用 TFT_eSPI、ArduinoJson、ESP32 Arduino Core 和 PlatformIO。

项目地址：[MrTangLuyao/Final-Dash-ESP32](https://github.com/MrTangLuyao/Final-Dash-ESP32)
