# ESP32-S3 Super Mini v1.0.7 接线与刷机

这两个镜像适用于 **ESP32-S3 Super Mini · 4 MB Flash · 2 MB Quad PSRAM**，例如 ESP32-S3FH4R2 款。请先看板子或购买规格确认容量。

| 打印机 | 下载文件 | 验证范围 |
|---|---|---|
| Brother HL‑2260 · A4 单面 | `ESP32-S3-Super-Mini-HL-2260-v1.0.7-factory.bin` | 驱动与镜像已编译验证，实机出纸和页边距待验证 |
| Xprinter XP‑58TS · 58 mm | `ESP32-S3-Super-Mini-XP-58TS-v1.0.7-factory.bin` | 1.0.7 的 XP‑58TS 打印已用 iPhone 和安卓实测 |

## 1. 用 Type‑C 刷机

这是首次安装用的合并镜像，刷写地址是 **`0x0`**。刷入会清除板子已有的配网和 OTA 设置。若要保留这些设置，请先备份原板。

1. 断开打印机、OTG 转接头和板子的独立 5 V 电源。用支持数据传输的 Type‑C 线把板子直连电脑。
2. 按住板上的 **BOOT**，按一下 **RESET**，松开 RESET 后再松开 BOOT。
3. 在终端安装 esptool 5.x 并查看串口列表。

   ```sh
   python -m pip install "esptool>=5,<6"
   python -m serial.tools.list_ports
   ```

4. 按实际串口和打印机修改下面的命令。示例以 Brother HL‑2260 为例。macOS 的端口通常类似 `/dev/cu.usbmodem1101`，Windows 类似 `COM3`，Linux 类似 `/dev/ttyACM0`。macOS 或 Linux 上如果命令叫 `python3`，把示例中的 `python` 换成 `python3`。

   ```sh
   python -m esptool --chip esp32s3 --port "/dev/cu.usbmodem1101" --baud 115200 write-flash 0x0 ESP32-S3-Super-Mini-HL-2260-v1.0.7-factory.bin
   ```

5. 等待命令完成并校验成功。拔掉电脑 USB 线，再连接打印机和独立电源。如果串口暂时找不到，检查数据线并重新进下载模式。

[乐鑫 ESP32-S3 下载模式](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/advanced-topics/boot-mode-selection.html) · [esptool 刷写命令](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/esptool/basic-commands.html)

## 2. 运行时接线

- **打印机**用原装电源供电，USB 数据线通过 USB‑C OTG 转接头接 Super Mini。
- **Super Mini** 用稳定的 5 V 电源接板子的 `5V` 与 `GND`。连接独立电源和打印机前，先拔掉电脑的 USB 线。
- **USB VBUS** 需要约 5 V，打印机才会感知到主机。部分 Super Mini 板子的 5 V 引脚与 Type‑C VBUS 之间有单向二极管。若打印盒一直显示 `NO PRINTER`，先确认打印机开机及转接头支持 OTG，再测量 OTG 转接头 USB‑A 口的 VBUS 对 GND。没有 5 V 时，用有独立 VBUS 供电的 USB Host 转接方案，接线前核对板型和电源路径。

可选的 **0.91 英寸 128×32 SSD1306 I²C OLED** 在断电时连接。屏幕以丝印为准。

| OLED | Super Mini |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SDA | GPIO8 |
| SCL 或 SCK | GPIO9 |

## 3. 手机配网和打印

1. 通电后，手机连接配网热点 **`MiniPrint-Setup`**，公开的配网密码是 **`MiniPrint107`**。这个密码只用于连接打印盒的配网热点。
2. 浏览器打开 **[http://192.168.4.1/](http://192.168.4.1/)**，进入「Wi‑Fi 联网」，扫描并选择自己的 **2.4 GHz** 路由器，输入该路由器的密码。设备把配置保存在本机。
3. 手机切回同一路由器。OLED 上显示盒子的 IP，打印机就绪后亮绿灯。打开系统「打印」并选择相应的打印队列。

公开版使用相同的配网热点名和密码。建议只在可信场所配网，路由器连接稳定后配网热点会自动关闭。公开镜像的 OTA 密钥摘要为空，首次安装后通过 USB 更新。需要启用认证 OTA 的 XP‑58TS 用户可以从源码为自己的设备构建并设置独立密钥。

## 4. 校验下载文件

Release 附带 `SHA256SUMS.txt`。在 macOS 运行 `shasum -a 256 -c SHA256SUMS.txt`，在 Linux 运行 `sha256sum -c SHA256SUMS.txt`。Windows PowerShell 可用 `Get-FileHash <文件名> -Algorithm SHA256`，与校验文件内的对应值比较。

## 5. 复现公开版配置

从同一 Release 标签的源码构建。用 `.env.example` 开始，设 `WIFI_SSID=MiniPrint-Setup`、`WIFI_PASSWORD=MiniPrint107` 和 `MODE=normal`，`OTA_UPDATE_KEY_SHA256` 及 WebDAV 字段留空。主机名分别为 `mini-hl2260`、`mini-xp58ts`，打印机显示名分别为 `Brother HL-2260 (Mini AirPrint)`、`Xprinter XP-58TS (Mini AirPrint)`。选择 `supermini-hl2260-test` 或 `supermini-xp58ts-test` 构建，合并各自生成的引导程序、分区表、OTA 初始数据和应用镜像。
