# CardputerZero SSH Client

[English](./README.md)

M5Cardputer / M5Cardputer-ADV 上运行的轻量 SSH 终端客户端。项目使用 ESP32 WiFi 连接远程主机，通过 `libssh` 打开交互式 shell，并在 Cardputer 屏幕上渲染一个简化的 ANSI 终端。

![Running htop on Cardputer](./DSC00373.JPG)

![Normal shell display on Cardputer](./DSC00374.JPG)

## 功能特性

- WiFi + SSH 密码登录
- 交互式远程 shell
- PTY 尺寸自动按屏幕字符网格计算
- ANSI CSI 终端序列解析
- 16 色、256 色和部分 true color 映射
- UTF-8、CJK 双宽字符和盒绘制字符处理
- 脏格重绘和光标闪烁，减少整屏刷新
- Fn 方向键、Fn+数字 F1-F12、Ctrl 组合键、Alt 前缀、Tab、Shift+Tab、Backspace、ESC
- 可选将 WiFi / SSH 信息保存到 SD 卡

## 硬件与软件

硬件：

- M5Stack Cardputer 或 M5Cardputer-ADV
- USB-C 数据线
- 可选 microSD 卡，用于保存连接信息

软件：

- Arduino IDE 2.x
- M5Stack ESP32 板卡包
- `M5Cardputer` Arduino 库
- `LibSSH-ESP32` Arduino 库

详细安装和上传步骤见：[docs/UPLOAD_GUIDE.zh-CN.md](./docs/UPLOAD_GUIDE.zh-CN.md)。

## 快速开始

```bash
git clone https://github.com/lxzcl/CardputerZero-SSHclient.git
cd CardputerZero-SSHclient
```

然后用 Arduino IDE 打开 `CardputerZero-SSHclient.ino`，选择 `M5Cardputer` 板卡和正确串口，点击 Upload。

首次启动时，屏幕会依次询问：

1. 是否读取已保存 WiFi 配置
2. WiFi SSID
3. WiFi 密码
4. 是否保存 WiFi 配置到 SD 卡
5. 是否读取已保存 SSH 配置
6. SSH Host
7. SSH User
8. SSH Password
9. 是否保存 SSH 配置到 SD 卡

连接成功后会进入远程 shell。

## 按键说明

| 操作 | 发送到远端 |
| --- | --- |
| 普通字符 | 对应字符 |
| Enter | `CR` |
| Del / Backspace | `DEL` |
| Tab | `TAB` |
| Shift + Tab | `ESC [ Z` |
| Ctrl + 字母 | 控制字符，例如 Ctrl+C |
| Alt + 字符 | `ESC` 前缀 + 字符 |
| Fn + 方向键 | 方向键序列 |
| Fn + 数字 / 功能层 | F1-F12 |
| Fn + ` / ~ | `ESC` |
| Fn + Del | Delete |

## SD 卡文件

如果选择保存配置，程序会在 SD 卡中写入：

- `/sshclient/session.wifi`
- `/sshclient/session.ssh`

注意：当前保存格式是明文。不要把存有真实密码的 SD 卡交给不可信设备，也不要把这些文件提交到仓库。

## 项目结构

```text
.
├── CardputerZero-SSHclient.ino   # 主固件源码
├── DSC00373.JPG                  # htop 运行效果
├── DSC00374.JPG                  # 普通 shell 展示
├── README.md                     # 英文默认文档
├── README.zh-CN.md               # 中文文档
└── docs/
    ├── UPLOAD_GUIDE.md           # 英文上传指南
    └── UPLOAD_GUIDE.zh-CN.md     # 中文上传指南
```

## 当前限制

- 目前只实现密码认证，没有私钥认证。
- 没有 known_hosts 指纹校验流程。
- WiFi 连接失败时没有交互式重试菜单。
- 终端模拟器覆盖了常见 shell / TUI 场景，但不是完整 xterm 实现。

## 参考

- [M5Stack Arduino Board Manager](https://docs.m5stack.com/en/arduino/arduino_board)
- [M5Cardputer Arduino upload guide](https://docs.m5stack.com/en/arduino/m5cardputer/program)
- [M5Cardputer library](https://github.com/m5stack/M5Cardputer)
- [LibSSH-ESP32](https://github.com/ewpa/LibSSH-ESP32)
