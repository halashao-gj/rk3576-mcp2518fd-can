# RK3576 + MCP2518FD CAN 通信适配记录

记录日期：2026-06-15

## 仓库结构

```text
can-test/                         SocketCAN 用户态测试程序
device-tree/overlays/             RK3576 SPI1-M0 MCP2518FD overlay
docs/                             mcp251xfd 驱动源码阅读笔记
kernel/drivers/net/can/spi/       已加入 ethtool 统计的 mcp251xfd 驱动源码快照
kernel-patches/                   可应用到 kernel-6.1 的驱动改动 patch
```

## 1. 项目目标

在 LubanCat RK3576 板子上，通过 SPI1-M0 外接 MCP2518FD CAN-FD 控制器模块，使 Linux 内核识别出 `can0`，并通过 SocketCAN 完成与 PCAN-USB 的 CAN 双向通信。

当前阶段结论：

- 设备树 overlay 已适配 MCP2518FD。
- 内核已加载 `mcp251xfd` 驱动并生成 `can0`。
- `can0` 工作在 500 kbit/s。
- 板子和 PCAN-USB 已完成双向收发。
- 用户态 SocketCAN 测试程序 `can-test` 已验证可收发 CAN 帧。

## 2. 硬件连接

整体链路：

```text
RK3576 板子 SPI1-M0
    ↓
MCP2518FD SPI-CANFD 模块
    ↓
CAN_H / CAN_L / GND
    ↓
PCAN-USB
    ↓
Windows PCAN-View
```

PCAN-USB DB9 侧连接：

```text
Pin 7 = CAN_H
Pin 2 = CAN_L
Pin 3 = GND
```

MCP2518FD 模块当前验证可用配置：

- 使用 5V 供电。
- 模块外部晶振实测应按 20 MHz 配置。
- PCAN-View 波特率设置为 500 kbit/s。

## 3. 内核配置

内核需要打开 CAN、SPI 和 MCP251XFD 驱动相关配置。

已确认的关键配置：

```text
CONFIG_CAN=y
CONFIG_CAN_DEV=y
CONFIG_CAN_MCP251XFD=y
CONFIG_SPI_ROCKCHIP=y
CONFIG_REGMAP_SPI=y
CONFIG_CRC16=y
```

其中：

- `CONFIG_CAN`：启用 Linux CAN 子系统。
- `CONFIG_CAN_DEV`：启用 CAN 网络设备支持。
- `CONFIG_CAN_MCP251XFD`：启用 MCP2517FD / MCP2518FD 驱动。
- `CONFIG_SPI_ROCKCHIP`：启用 Rockchip SPI 控制器驱动。
- `CONFIG_REGMAP_SPI`：MCP251XFD 驱动通过 SPI regmap 访问芯片寄存器。
- `CONFIG_CRC16`：MCP251XFD 驱动使用 CRC 相关功能。

## 4. 设备树 overlay 改动

设备树文件：

```text
/home/luban/lubancat/sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/overlay/rk3576-lubancat-spi1-m0-overlay.dts
```

核心改动是把原来的 `spidev` 节点替换为 MCP2518FD CAN 控制器节点。

### 4.1 固定时钟节点

```dts
can0_osc: can0-osc {
    compatible = "fixed-clock";
    #clock-cells = <0>;
    clock-frequency = <20000000>;
};
```

关键点：

- 这里必须配置为 `20000000`，即 20 MHz。
- 之前如果按 40 MHz 配置，会出现板子设置 500 kbit/s，但 PCAN 需要设置成 250 kbit/s 才能通信的现象。
- 这个现象说明内核里配置的控制器时钟比真实晶振大了一倍。

### 4.2 SPI1 上的 MCP2518FD 节点

```dts
can0: can@0 {
    compatible = "microchip,mcp2518fd";
    reg = <0>;
    clocks = <&can0_osc>;
    spi-max-frequency = <10000000>;

    interrupt-parent = <&gpio4>;
    interrupts = <RK_PA0 IRQ_TYPE_LEVEL_LOW>;

    pinctrl-names = "default";
    pinctrl-0 = <&mcp2518fd_int>;

    status = "okay";
};
```

说明：

- `compatible = "microchip,mcp2518fd"` 用于匹配内核中的 `mcp251xfd` 驱动。
- `reg = <0>` 表示使用 SPI 片选 CS0。
- `clocks = <&can0_osc>` 绑定 MCP2518FD 外部晶振。
- `spi-max-frequency = <10000000>` 表示 SPI 通信最高 10 MHz。
- `interrupt-parent = <&gpio4>` 和 `interrupts = <RK_PA0 IRQ_TYPE_LEVEL_LOW>` 表示中断脚使用 GPIO4_A0，低电平触发。

### 4.3 中断引脚 pinctrl

```dts
mcp2518fd {
    mcp2518fd_int: mcp2518fd-int {
        rockchip,pins = <4 RK_PA0 RK_FUNC_GPIO &pcfg_pull_up>;
    };
};
```

说明：

- 将 GPIO4_A0 配置为 GPIO 功能。
- 使用上拉配置，作为 MCP2518FD 的中断输入脚。

## 5. 编译和部署 overlay

在内核源码目录：

```bash
cd /home/luban/lubancat/sdk/kernel-6.1
```

同步配置：

```bash
make ARCH=arm64 \
  CROSS_COMPILE=/home/luban/lubancat/sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu- \
  olddefconfig
```

编译 dtbo：

```bash
make ARCH=arm64 \
  CROSS_COMPILE=/home/luban/lubancat/sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu- \
  rockchip/overlay/rk3576-lubancat-spi1-m0-overlay.dtbo
```

生成文件：

```text
/home/luban/lubancat/sdk/kernel-6.1/arch/arm64/boot/dts/rockchip/overlay/rk3576-lubancat-spi1-m0-overlay.dtbo
```

传输到板子：

```bash
scp arch/arm64/boot/dts/rockchip/overlay/rk3576-lubancat-spi1-m0-overlay.dtbo \
  cat@192.168.137.24:/tmp/rk3576-lubancat-spi1-m0-overlay.dtbo.new
```

在板子上覆盖启动使用的 overlay：

```bash
sudo cp /tmp/rk3576-lubancat-spi1-m0-overlay.dtbo.new \
  /boot/dtb/overlay/rk3576-lubancat-spi1-m0-overlay.dtbo
sync
```

板子当前 overlay 启用位置：

```text
/boot/uEnv/uEnv.txt
```

其中包含：

```text
dtoverlay=/dtb/overlay/rk3576-lubancat-spi1-m0-overlay.dtbo
```

修改 dtbo 后需要重启：

```bash
sudo reboot
```

## 6. 板子启动后验证命令

登录板子：

```bash
ssh cat@192.168.137.24
```

查看 `can0` 是否存在：

```bash
ip link show
```

查看 MCP2518FD 驱动日志：

```bash
dmesg | grep -Ei "mcp251|spi1|can" | tail -80
```

正常日志中应出现类似内容：

```text
mcp251xfd spi1.0 can0: MCP2518FD ... o:20.00MHz c:20.00MHz ... successfully initialized.
```

查看 CAN 设备详情：

```bash
ip -details link show can0
```

正常应看到：

```text
clock 20000000
parentbus spi parentdev spi1.0
```

## 7. 启动 can0

每次测试前可以先重新设置 `can0`：

```bash
sudo ip link set can0 down 2>/dev/null || true
sudo ip link set can0 up type can bitrate 500000 sample-point 0.875 restart-ms 100
```

查看状态：

```bash
ip -details -statistics link show can0
```

正常状态：

```text
can state ERROR-ACTIVE
bitrate 500000 sample-point 0.875
clock 20000000
```

## 8. can-utils 验证

板子接收：

```bash
candump can0
```

PCAN-View 发送：

```text
ID: 123
Length: 4
Data: 11 22 33 44
Bit rate: 500 kbit/s
```

板子应收到类似：

```text
can0  123   [4]  11 22 33 44
```

板子发送：

```bash
cansend can0 123#11223344
```

PCAN-View 的 Receive 区应收到：

```text
ID: 123
Length: 4
Data: 11 22 33 44
```

## 9. SocketCAN 用户态测试程序

程序目录：

WSL 本地：

```text
/home/luban/lubancat/driver-study/can-test/can-test.c
```

板子上：

```text
/home/cat/linux_driver/can-test/can-test.c
```

编译：

```bash
cd /home/cat/linux_driver/can-test
gcc can-test.c -o can-test
```

### 9.1 当前功能

`can-test` 当前已经实现：

```text
recv       接收所有 CAN 帧
recv-id    只接收指定 ID
log        接收并保存到日志文件
send       单次发送
send-loop  周期发送
```

接收所有帧：

```bash
./can-test recv can0
```

PCAN-View 发送 `123#11223344` 后，程序输出类似：

```text
listening on can0...
[1] 22:27:49.561 id=0x123 dlc=4 data=11 22 33 44
```

只接收指定 ID：

```bash
./can-test recv-id can0 123
```

说明：

- 只接收 `ID = 0x123` 的报文。
- 程序使用 SocketCAN 的 `CAN_RAW_FILTER` 做内核层过滤。
- 这比用户态收到全部帧后再 `if` 判断更接近实际项目写法。

接收并保存日志：

```bash
./can-test log can0 can.log
```

说明：

- 终端实时打印 CAN 报文。
- 同时把相同内容追加保存到 `can.log`。
- 停止程序后可查看日志：

```bash
tail can.log
```

单次发送：

```bash
./can-test send can0 123#11223344
```

PCAN-View 应能收到对应报文。

周期发送：

```bash
./can-test send-loop can0 123#11223344 1000
```

说明：

- 每 `1000 ms` 发送一次 `123#11223344`。
- 按 `Ctrl+C` 停止。

### 9.2 程序主线

SocketCAN 程序的核心流程：

```text
main()
  ↓
handle_command()
  ↓
根据 argv[1] 判断 recv / recv-id / log / send / send-loop
  ↓
open_can_socket("can0")
  ↓
socket(PF_CAN, SOCK_RAW, CAN_RAW)
  ↓
ioctl(SIOCGIFINDEX) 查询 can0 的接口编号
  ↓
bind() 绑定到 can0
  ↓
send 模式：write() 发送 struct can_frame
recv 模式：read() 接收 struct can_frame
```

当前代码结构：

```text
main()
  ↓
handle_command()
  ├── recv      -> recv_frame()
  ├── recv-id   -> recv_frame(... filter ...)
  ├── log       -> log_frame()
  ├── send      -> send_frame()
  └── send-loop -> send_loop()
```

关键理解：

- `socket()` 是用户程序连接 Linux SocketCAN 子系统的入口。
- `ioctl(SIOCGIFINDEX)` 用于把 `"can0"` 这个名字转换成内核接口编号。
- `bind()` 把 socket 绑定到 `can0`。
- `struct can_frame` 是 Linux classic CAN 帧结构。
- `write()` 发送 CAN 帧。
- `read()` 接收 CAN 帧。
- `setsockopt(... CAN_RAW_FILTER ...)` 可在内核层过滤指定 CAN ID。
- `fopen()` / `fputs()` 用于把接收到的 CAN 帧保存到日志文件。

## 10. 当前验证结果

当前已经完成：

- 设备树 overlay 生效。
- `mcp251xfd` 驱动成功 probe。
- 系统生成 `can0`。
- `can0` 显示 `clock 20000000`。
- 板子与 PCAN-USB 在 500 kbit/s 下可双向通信。
- `can-test` 用户态程序可完成双向收发。
- `can-test recv` 已验证可接收所有帧。
- `can-test recv-id` 已验证可按指定 ID 过滤接收。
- `can-test send-loop` 已实现周期发送。
- `can-test log` 已实现接收并保存日志。

当前板子状态示例：

```text
can0: <NOARP,UP,LOWER_UP,ECHO>
can state ERROR-ACTIVE
bitrate 500000 sample-point 0.875
clock 20000000
parentbus spi parentdev spi1.0
```

驱动日志示例：

```text
mcp251xfd spi1.0 can0: MCP2518FD ... o:20.00MHz c:20.00MHz ... successfully initialized.
```

## 11. 后续计划

如果项目目标是“让 MCP2518FD CAN 通信跑起来”，当前阶段可以认为已经完成。

如果项目目标是“Linux 驱动学习/驱动项目”，建议继续做：

1. 整理 `can-test` 代码说明，作为 SocketCAN 用户态测试工具成果。
2. 开始整理 `mcp251xfd` 驱动源码分析笔记。
3. 分析驱动 probe 流程：

```text
设备树 compatible
  ↓
SPI 设备匹配
  ↓
mcp251xfd_probe()
  ↓
注册 CAN 网络设备
  ↓
生成 can0
```

4. 分析发送路径：

```text
用户态 write()
  ↓
SocketCAN
  ↓
mcp251xfd_start_xmit()
  ↓
SPI 写 MCP2518FD TX FIFO
  ↓
CAN 总线发送
```

5. 分析接收路径：

```text
CAN 总线接收
  ↓
MCP2518FD 中断
  ↓
mcp251xfd 中断处理
  ↓
读取 RX FIFO
  ↓
SocketCAN
  ↓
用户态 read()
```

## 12. 常用命令汇总

板子启动 CAN：

```bash
sudo ip link set can0 down 2>/dev/null || true
sudo ip link set can0 up type can bitrate 500000 sample-point 0.875 restart-ms 100
```

查看 CAN 状态：

```bash
ip -details -statistics link show can0
```

查看驱动日志：

```bash
dmesg | grep -Ei "mcp251|spi1|can" | tail -80
```

can-utils 接收：

```bash
candump can0
```

can-utils 发送：

```bash
cansend can0 123#11223344
```

自写程序接收：

```bash
./can-test recv can0
```

自写程序按 ID 过滤接收：

```bash
./can-test recv-id can0 123
```

自写程序保存日志：

```bash
./can-test log can0 can.log
```

自写程序发送：

```bash
./can-test send can0 123#11223344
```

自写程序周期发送：

```bash
./can-test send-loop can0 123#11223344 1000
```

## 13. 驱动优化：通过 ethtool 导出 MCP251XFD 诊断统计

### 13.1 优化场景

当前项目已经能完成 CAN 双向通信，但真实项目里还需要回答这些问题：

```text
1. can0 没收到数据时，是没有中断，还是中断来了但 RX 入队失败？
2. 板子发送后 PCAN 没收到，是 TX 没完成，还是总线错误？
3. 现场通信偶发异常时，能不能不用刷 dmesg 日志，也能看到驱动内部状态？
```

因此在 `mcp251xfd` 驱动中增加 `ethtool -S can0` 私有统计项，用标准网络设备诊断接口导出驱动内部计数。

### 13.2 改动文件

```text
drivers/net/can/spi/mcp251xfd/mcp251xfd.h
drivers/net/can/spi/mcp251xfd/mcp251xfd-ethtool.c
drivers/net/can/spi/mcp251xfd/mcp251xfd-core.c
drivers/net/can/spi/mcp251xfd/mcp251xfd-rx.c
drivers/net/can/spi/mcp251xfd/mcp251xfd-tef.c
```

### 13.3 新增统计项

```text
mcp251xfd_irq_count        驱动中断处理次数
mcp251xfd_rx_count         成功接收并提交到 SocketCAN 的帧数
mcp251xfd_tx_count         TX Event FIFO 确认的发送完成帧数
mcp251xfd_rx_drop_count    RX 分配 skb 或入队失败次数
mcp251xfd_bus_error_count  CAN 总线错误次数
```

### 13.4 技术点

```text
1. 在 struct mcp251xfd_priv 中增加驱动私有统计结构。
2. 使用 atomic64_t 保存计数，避免中断线程和查询路径并发读写问题。
3. 在 mcp251xfd_irq() 中统计 IRQ 次数。
4. 在 RX 路径统计成功接收和 RX drop。
5. 在 TEF 路径统计发送完成。
6. 在 bus error 路径统计 CAN 总线错误。
7. 在 mcp251xfd-ethtool.c 中实现 get_strings/get_sset_count/get_ethtool_stats。
```

### 13.5 编译命令

只编译驱动目录，先验证语法和链接：

```bash
make ARCH=arm64 \
  CROSS_COMPILE=/home/luban/lubancat/sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu- \
  drivers/net/can/spi/mcp251xfd/
```

由于 `CONFIG_CAN_MCP251XFD=y`，驱动是内建进内核，需要重新编译 `Image`：

```bash
make ARCH=arm64 \
  CROSS_COMPILE=/home/luban/lubancat/sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu- \
  Image -j$(nproc)
```

### 13.6 部署新内核

```bash
scp arch/arm64/boot/Image cat@192.168.137.24:/tmp/Image.new
```

板子上执行：

```bash
sudo cp /tmp/Image.new /boot/Image-6.1.99-rk3576
sync
sudo reboot
```

### 13.7 验证命令

重启后查看统计项：

```bash
ethtool -S can0
```

启动 CAN：

```bash
sudo ip link set can0 down 2>/dev/null || true
sudo ip link set can0 up type can bitrate 500000 sample-point 0.875 restart-ms 100
```

PCAN 发送报文后再次查看：

```bash
ethtool -S can0
```

预期：

```text
mcp251xfd_irq_count 会增长
mcp251xfd_rx_count 会增长
mcp251xfd_rx_drop_count 正常应保持 0
mcp251xfd_bus_error_count 正常应保持 0
```

板子发送报文：

```bash
./can-test send can0 123#11223344
```

再次查看：

```bash
ethtool -S can0
```

预期：

```text
mcp251xfd_tx_count 会增长
```
