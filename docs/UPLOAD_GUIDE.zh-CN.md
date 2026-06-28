# 从拉代码到上传设备

[English](./UPLOAD_GUIDE.md)

这份指南面向第一次拿到项目代码的人，目标是把固件编译并上传到 M5Cardputer。

## 1. 准备工具

安装 Arduino IDE 2.x：

- https://www.arduino.cc/en/software

准备硬件：

- M5Cardputer 或 M5Cardputer-ADV
- 一根支持数据传输的 USB-C 线
- 可选 microSD 卡

如果电脑插入设备后看不到串口，先按 M5Stack 官方文档安装对应 USB 串口驱动。

## 2. 安装 M5Stack 板卡包

打开 Arduino IDE：

1. 进入 `File` -> `Preferences`
2. 在 `Additional boards manager URLs` 中加入：

```text
https://static-cdn.m5stack.com/resource/arduino/package_m5stack_index.json
```

3. 打开 `Tools` -> `Board` -> `Boards Manager`
4. 搜索 `M5Stack`
5. 安装 M5Stack 的 ESP32 板卡包

## 3. 安装依赖库

打开 `Sketch` -> `Include Library` -> `Manage Libraries...`。

安装：

- `M5Cardputer`
- `LibSSH-ESP32`

安装 `M5Cardputer` 时，如果 Arduino IDE 提示安装依赖库，选择全部安装。

## 4. 拉取项目代码

```bash
git clone https://github.com/lxzcl/CardputerZero-SSHclient.git
cd CardputerZero-SSHclient
```

如果是下载 ZIP，解压后的目录名可能带有 `-main`。Arduino IDE 要求 sketch 目录名和 `.ino` 文件名一致。推荐把目录改名为：

```text
CardputerZero-SSHclient
```

## 5. 打开工程

在 Arduino IDE 中打开：

```text
CardputerZero-SSHclient.ino
```

确认窗口标题或 sketch 名称是 `CardputerZero-SSHclient`。

## 6. 进入下载模式

M5Stack 官方文档建议上传前让 Cardputer 进入下载模式：

1. 将设备顶部开关拨到 `OFF`
2. 按住顶部开关旁边的 `G0` 按钮
3. 用 USB-C 数据线连接电脑
4. 松开 `G0`

设备进入下载模式后，再到 Arduino IDE 中选择板卡和端口。

## 7. 选择板卡和端口

连接 Cardputer 到电脑，然后在 Arduino IDE 中设置：

1. `Tools` -> `Board` -> `M5Stack` -> `M5Cardputer`
2. `Tools` -> `Port` -> 选择新出现的串口
3. `Tools` -> `USB CDC On Boot` -> `Enabled`，如果该选项存在
4. `Tools` -> `Upload Speed` 可保持默认；如果上传不稳定，改成较低速度

不同版本的 M5Stack 板卡包菜单项可能略有差异。关键是板卡选择 `M5Cardputer`，端口选择实际连接设备的串口。

## 8. 编译和上传

点击 Arduino IDE 左上角的 `Verify` 先编译。

编译通过后点击 `Upload` 上传到设备。

如果上传失败：

- 确认 USB-C 线支持数据传输
- 重新插拔设备并重新选择端口
- 降低上传速度
- 关闭占用串口的串口监视器或其他程序
- 重新安装或更新 M5Stack 板卡包

上传完成后，将顶部开关拨回 `ON` 并重启设备。

## 9. 首次运行

上传完成后设备会启动并显示：

```text
SSH Client v5.9
```

如果没有 SD 卡，会进入手动配置模式。

依次输入：

1. WiFi SSID
2. WiFi 密码
3. SSH 主机地址或域名
4. SSH 用户名
5. SSH 密码

如果插入了 SD 卡，程序会询问是否保存 WiFi / SSH 配置。保存后下次启动可以直接读取。

## 10. 远程主机建议

远程 SSH 服务需要支持密码登录。Linux 主机通常需要确认：

```bash
sudo systemctl status ssh
```

如果服务未安装或未启用，可根据发行版安装 OpenSSH Server。

为了获得更好的终端效果，远端建议安装：

```bash
sudo apt install htop
```

进入 shell 后运行：

```bash
htop
```

即可看到类似项目首页图片的 TUI 效果。

## 11. 安全提醒

当前版本使用密码登录，并且 SD 卡保存的配置是明文。建议：

- 只在可信网络中测试
- 不要把真实生产服务器密码保存到 SD 卡
- 不要把 `/sshclient/session.wifi` 或 `/sshclient/session.ssh` 上传到任何公开位置

## 参考链接

- M5Stack 板卡包安装：https://docs.m5stack.com/en/arduino/arduino_board
- M5Cardputer 编译上传：https://docs.m5stack.com/en/arduino/m5cardputer/program
- M5Cardputer 库：https://github.com/m5stack/M5Cardputer
- LibSSH-ESP32：https://github.com/ewpa/LibSSH-ESP32
