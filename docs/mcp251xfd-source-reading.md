# mcp251xfd 驱动源码阅读框架

创建日期：2026-06-16

目标：不要从头硬啃源码，而是带着“can0 是怎么出来的、up 后做了什么、收发怎么走、我加的 ethtool 统计怎么生效”这几个问题去读。

## 0. 先记住整体链路

```text
设备树 compatible = "microchip,mcp2518fd"
        ↓
SPI core 匹配 mcp251xfd 驱动
        ↓
mcp251xfd_probe()
        ↓
register_candev()
        ↓
系统出现 can0
        ↓
ip link set can0 up
        ↓
mcp251xfd_open()
        ↓
芯片启动、申请 IRQ、开启收发
        ↓
SocketCAN send/recv
        ↓
start_xmit / irq / rx / tef
```

## 1. probe：设备树怎么变成 can0

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-core.c
mcp251xfd_probe() 约 2005 行
```

你读这个函数时，不要陷进每个小函数，先看主干。

简化框架：

```c
static int mcp251xfd_probe(struct spi_device *spi)
{
    /*
     * 1. 检查设备树中断是否存在。
     *    没有 IRQ，驱动直接失败，因为 MCP2518FD 靠 INT 引脚通知主控。
     */
    if (!spi->irq)
        return error;

    /*
     * 2. 获取可选资源。
     *    这些通常来自设备树：rx-int GPIO、vdd regulator、xceiver regulator、clock。
     */
    rx_int = devm_gpiod_get_optional(...);
    reg_vdd = devm_regulator_get_optional(...);
    reg_xceiver = devm_regulator_get_optional(...);
    clk = devm_clk_get_optional(...);

    /*
     * 3. 获取 MCP2518FD 外部晶振频率。
     *    你的板子这里最终必须是 20 MHz。
     */
    if (clk)
        freq = clk_get_rate(clk);
    else
        read_property("clock-frequency", &freq);

    /*
     * 4. 检查时钟频率是否合法。
     *    频率错了，CAN bit timing 就会算错。
     */
    if (freq too low or too high)
        return error;

    /*
     * 5. 分配 CAN 网络设备。
     *    alloc_candev() 之后才有 net_device 和驱动私有数据 priv。
     */
    ndev = alloc_candev(sizeof(struct mcp251xfd_priv), tx_echo_num);
    priv = netdev_priv(ndev);

    /*
     * 6. 初始化 priv。
     *    保存 spi、clock、regulator、rx_int 等资源。
     */
    priv->spi = spi;
    priv->clk = clk;
    priv->rx_int = rx_int;

    /*
     * 7. 设置 CAN 能力和 netdev 操作函数。
     *    open/stop/start_xmit 都是这里挂进去的。
     */
    ndev->netdev_ops = &mcp251xfd_netdev_ops;
    mcp251xfd_ethtool_init(priv);

    /*
     * 8. 初始化 SPI regmap、RAM、芯片信息。
     */
    mcp251xfd_regmap_init(...);
    mcp251xfd_register_get_dev_id(...);

    /*
     * 9. 注册 CAN 网络设备。
     *    成功后，系统中出现 can0。
     */
    register_candev(ndev);

    return 0;
}
```

你要读懂的问题：

```text
1. 为什么没有 spi->irq 就失败？
2. clock-frequency 为什么会影响 CAN 波特率？
3. alloc_candev() 和 netdev_priv() 是什么关系？
4. register_candev() 成功后为什么系统会出现 can0？
5. ndev->netdev_ops 是在哪里设置的？
```

## 2. open：ip link set can0 up 后发生了什么

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-core.c
mcp251xfd_open() 约 1594 行
```

触发命令：

```bash
sudo ip link set can0 up type can bitrate 500000 sample-point 0.875 restart-ms 100
```

简化框架：

```c
static int mcp251xfd_open(struct net_device *ndev)
{
    /*
     * 1. 从 net_device 取出驱动私有数据。
     */
    priv = netdev_priv(ndev);
    spi = priv->spi;

    /*
     * 2. 打开 CAN 通用层。
     *    这里会检查 bit timing 等 CAN 层配置。
     */
    err = open_candev(ndev);
    if (err)
        return err;

    /*
     * 3. 恢复设备运行时电源。
     */
    err = pm_runtime_resume_and_get(...);
    if (err)
        goto out_close_candev;

    /*
     * 4. 分配 RX/TX/TEF ring。
     *    后面收发都依赖这些环形缓冲。
     */
    err = mcp251xfd_ring_alloc(priv);
    if (err)
        goto out_pm_runtime_put;

    /*
     * 5. 使能外部 CAN transceiver。
     */
    err = mcp251xfd_transceiver_enable(priv);
    if (err)
        goto out_ring_free;

    /*
     * 6. 启动 MCP2518FD 芯片。
     *    会配置模式、bit timing、FIFO、过滤器等。
     */
    err = mcp251xfd_chip_start(priv);
    if (err)
        goto out_transceiver_disable;

    /*
     * 7. 初始化时间戳和 RX offload。
     */
    mcp251xfd_timestamp_init(priv);
    can_rx_offload_enable(&priv->offload);

    /*
     * 8. 创建工作队列，处理部分 TX 工作。
     */
    priv->wq = alloc_ordered_workqueue(...);

    /*
     * 9. 申请 threaded IRQ。
     *    MCP2518FD 拉低 INT 后，会进 mcp251xfd_irq()。
     */
    err = request_threaded_irq(spi->irq, NULL, mcp251xfd_irq, ...);
    if (err)
        goto out_destroy_workqueue;

    /*
     * 10. 开启芯片中断，启动网络发送队列。
     */
    mcp251xfd_chip_interrupts_enable(priv);
    netif_start_queue(ndev);

    return 0;

    /*
     * 11. 失败路径按相反顺序释放资源。
     *     这就是内核里常见的 goto 清理结构。
     */
out_destroy_workqueue:
    destroy_workqueue(priv->wq);
out_transceiver_disable:
    mcp251xfd_transceiver_disable(priv);
out_close_candev:
    close_candev(ndev);
    return err;
}
```

你要读懂的问题：

```text
1. open_candev() 是 CAN 通用层，不是 MCP2518FD 私有逻辑。
2. mcp251xfd_chip_start() 才是真正把芯片配置到工作状态。
3. request_threaded_irq() 把硬件 INT 和 mcp251xfd_irq() 连接起来。
4. netif_start_queue() 之后，网络层才可以调用 start_xmit 发送。
```

## 3. start_xmit：用户态发送怎么进驱动

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-tx.c
mcp251xfd_start_xmit() 约 203 行
```

触发命令：

```bash
cansend can0 123#11223344
./can-test send can0 123#11223344
```

简化框架：

```c
netdev_tx_t mcp251xfd_start_xmit(struct sk_buff *skb,
                                 struct net_device *ndev)
{
    /*
     * 1. SocketCAN 把用户态 CAN 帧包装成 skb。
     *    这里拿到的已经不是原始 write() 参数，而是网络栈的 skb。
     */
    priv = netdev_priv(ndev);

    /*
     * 2. 检查 TX ring 是否还有空间。
     *    没空间就停止队列，等 TEF 回来释放空间。
     */
    if (tx_ring_full)
        netif_stop_queue(ndev);

    /*
     * 3. 把 skb 转成 MCP2518FD 硬件 TX object。
     */
    mcp251xfd_tx_obj_from_skb(...);

    /*
     * 4. 通过 SPI/regmap 写入芯片 TX FIFO。
     */
    mcp251xfd_tx_obj_write(...);

    /*
     * 5. 触发芯片发送。
     */
    mcp251xfd_tx_tail_set(...);

    return NETDEV_TX_OK;
}
```

你要读懂的问题：

```text
1. 用户态 write() 为什么最后变成 sk_buff？
2. start_xmit 只是提交发送，不代表硬件已经发完。
3. 真正确认发送完成，要看 TEF 路径。
```

## 4. TEF：为什么 TX 统计放在这里

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-tef.c
mcp251xfd_handle_tefif_one() 约 87 行
mcp251xfd_handle_tefif() 约 179 行
```

TEF 是 Transmit Event FIFO，表示 MCP2518FD 发送完成事件。

简化框架：

```c
static int mcp251xfd_handle_tefif_one(...)
{
    /*
     * 1. 从 TEF 中读出一个发送完成事件。
     */
    seq = FIELD_GET(...);

    /*
     * 2. 找到对应的 echo skb。
     */
    skb = priv->can.echo_skb[tef_tail];

    /*
     * 3. 通知 SocketCAN：这帧已经发送完成。
     */
    stats->tx_bytes += can_rx_offload_get_echo_skb(...);
    stats->tx_packets++;

    /*
     * 4. 我们新增的统计点。
     *    放这里比放 start_xmit 更准确，因为这里代表硬件确认完成。
     */
    atomic64_inc(&priv->drv_stats.tx_count);

    priv->tef->tail++;
    return 0;
}
```

你要读懂的问题：

```text
1. 为什么 start_xmit 不是“发送完成”？
2. TEF 和 echo_skb 是怎么对应的？
3. tx_count 放在 TEF 路径为什么更准确？
```

## 5. irq：MCP2518FD 怎么通知 Linux 有事发生

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-core.c
mcp251xfd_irq() 约 1432 行
```

简化框架：

```c
static irqreturn_t mcp251xfd_irq(int irq, void *dev_id)
{
    priv = dev_id;

    /*
     * 1. 我们新增的统计点。
     *    只要进入驱动中断线程，就说明 INT 触发过。
     */
    atomic64_inc(&priv->drv_stats.irq_count);

    /*
     * 2. 读取芯片中断状态。
     *    MCP2518FD 是 SPI 外设，所以要通过 SPI 读寄存器。
     */
    mcp251xfd_read_status(...);

    /*
     * 3. 如果有 RX 中断，处理 RX FIFO。
     */
    if (RX interrupt)
        mcp251xfd_handle_rxif(priv);

    /*
     * 4. 如果有 TEF 中断，处理发送完成事件。
     */
    if (TEF interrupt)
        mcp251xfd_handle_tefif(priv);

    /*
     * 5. 如果有 bus error，处理错误帧。
     */
    if (bus error interrupt)
        mcp251xfd_handle_ivmif(priv);

    return IRQ_HANDLED;
}
```

你要读懂的问题：

```text
1. 为什么 SPI 外设必须靠中断通知主控？
2. irq 里为什么会分 RX、TEF、error 多种事件？
3. mcp251xfd_irq_count 增长但 rx_count 不增长，可能说明什么？
```

## 6. rx：收到 CAN 帧后怎么交给 SocketCAN

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-rx.c
mcp251xfd_handle_rxif_one() 约 156 行
mcp251xfd_handle_rxif_ring() 约 206 行
mcp251xfd_handle_rxif() 约 256 行
```

简化框架：

```c
static int mcp251xfd_handle_rxif_one(...)
{
    /*
     * 1. 根据硬件帧类型分配 SocketCAN skb。
     *    CAN FD 用 alloc_canfd_skb，普通 CAN 用 alloc_can_skb。
     */
    if (hw_rx_obj->flags & FDF)
        skb = alloc_canfd_skb(...);
    else
        skb = alloc_can_skb(...);

    /*
     * 2. 分配失败，说明内存或队列压力有问题。
     *    这是我们新增 rx_drop_count 的一个统计点。
     */
    if (!skb) {
        stats->rx_dropped++;
        atomic64_inc(&priv->drv_stats.rx_drop_count);
        return 0;
    }

    /*
     * 3. 把 MCP2518FD 硬件 RX object 转成 SocketCAN can_frame/canfd_frame。
     */
    mcp251xfd_hw_rx_obj_to_skb(priv, hw_rx_obj, skb);

    /*
     * 4. 把 skb 丢给 CAN RX offload，再进入 SocketCAN。
     */
    err = can_rx_offload_queue_timestamp(...);
    if (err) {
        stats->rx_fifo_errors++;
        atomic64_inc(&priv->drv_stats.rx_drop_count);
    } else {
        atomic64_inc(&priv->drv_stats.rx_count);
    }

    return 0;
}
```

你要读懂的问题：

```text
1. MCP2518FD 的硬件帧和 SocketCAN 的 can_frame 不是一个东西。
2. 驱动要负责“硬件格式 -> SocketCAN skb”的转换。
3. rx_count 增长说明驱动已经成功把帧交给 SocketCAN。
4. rx_drop_count 增长说明不是没收到，而是收到后交不上去。
```

## 7. bus error：为什么要统计总线错误

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-core.c
mcp251xfd_handle_ivmif() 约 950 行
```

简化框架：

```c
static int mcp251xfd_handle_ivmif(struct mcp251xfd_priv *priv)
{
    /*
     * 1. 读取 BDIAG1 错误诊断寄存器。
     */
    regmap_read(priv->map_reg, MCP251XFD_REG_BDIAG1, &bdiag1);

    /*
     * 2. 清除错误位。
     */
    regmap_write(priv->map_reg, MCP251XFD_REG_BDIAG1, 0);

    /*
     * 3. Linux CAN 通用统计。
     */
    priv->can.can_stats.bus_error++;

    /*
     * 4. 我们新增的驱动私有统计。
     */
    atomic64_inc(&priv->drv_stats.bus_error_count);

    /*
     * 5. 根据 BDIAG1 具体错误位，生成 SocketCAN error frame。
     *    例如 CRC、stuff、form、ack、bit0、bit1 等。
     */
    if (bdiag1 & CRCERR)
        cf->data[3] |= CAN_ERR_PROT_LOC_CRC_SEQ;

    if (bdiag1 & NACKERR)
        cf->can_id |= CAN_ERR_ACK;

    return 0;
}
```

你要读懂的问题：

```text
1. bus error 不是普通收发帧，它会生成 SocketCAN error frame。
2. BDIAG1 是 MCP2518FD 的错误诊断寄存器。
3. 后续优化可以在这里继续做“错误类型细分统计”。
```

## 8. ethtool：用户态怎么读到驱动统计

真实源码：

```text
/home/luban/lubancat/sdk/kernel-6.1/drivers/net/can/spi/mcp251xfd/mcp251xfd-ethtool.c
mcp251xfd_get_strings() 约 22 行
mcp251xfd_get_sset_count() 约 33 行
mcp251xfd_get_ethtool_stats() 约 43 行
mcp251xfd_ethtool_ops 约 161 行
```

触发命令：

```bash
ethtool -S can0
```

简化框架：

```c
static const char mcp251xfd_ethtool_stats[][ETH_GSTRING_LEN] = {
    "mcp251xfd_irq_count",
    "mcp251xfd_rx_count",
    "mcp251xfd_tx_count",
    "mcp251xfd_rx_drop_count",
    "mcp251xfd_bus_error_count",
};

static void mcp251xfd_get_strings(...)
{
    /*
     * 告诉 ethtool 每个统计项叫什么名字。
     */
    memcpy(data, mcp251xfd_ethtool_stats, sizeof(...));
}

static int mcp251xfd_get_sset_count(...)
{
    /*
     * 告诉 ethtool 一共有几个统计项。
     */
    return ARRAY_SIZE(mcp251xfd_ethtool_stats);
}

static void mcp251xfd_get_ethtool_stats(...)
{
    /*
     * 把驱动内部 atomic64_t 计数读出来。
     */
    data[0] = atomic64_read(&priv->drv_stats.irq_count);
    data[1] = atomic64_read(&priv->drv_stats.rx_count);
    data[2] = atomic64_read(&priv->drv_stats.tx_count);
    data[3] = atomic64_read(&priv->drv_stats.rx_drop_count);
    data[4] = atomic64_read(&priv->drv_stats.bus_error_count);
}

static const struct ethtool_ops mcp251xfd_ethtool_ops = {
    .get_strings = mcp251xfd_get_strings,
    .get_sset_count = mcp251xfd_get_sset_count,
    .get_ethtool_stats = mcp251xfd_get_ethtool_stats,
};
```

你要读懂的问题：

```text
1. ethtool -S can0 不是直接读变量，而是通过 net_device 的 ethtool_ops 回调。
2. get_strings 给名字，get_sset_count 给数量，get_ethtool_stats 给数值。
3. 这个接口比 printk 更适合长期诊断。
```

## 9. 你现在按这个顺序读

第一遍只读主干：

```text
1. mcp251xfd-ethtool.c
2. mcp251xfd.h 里的 struct mcp251xfd_priv
3. mcp251xfd_probe()
4. mcp251xfd_open()
5. mcp251xfd_irq()
6. mcp251xfd_handle_rxif_one()
7. mcp251xfd_start_xmit()
8. mcp251xfd_handle_tefif_one()
9. mcp251xfd_handle_ivmif()
```

第二遍带问题读：

```text
1. can0 是在哪里注册出来的？
2. ip link set can0 up 为什么会进入 open？
3. 中断为什么能找到 priv？
4. RX 硬件帧怎么变成 skb？
5. TX 为什么要等 TEF 才算完成？
6. ethtool -S 怎么从用户态拿到驱动内部计数？
```

第三遍再考虑继续优化：

```text
1. 在 BDIAG1 错误处理中增加 ACK/CRC/bit/form/stuff 分类统计。
2. 在用户态 can-test 做压力测试和速率统计。
3. 对比 ip -details -statistics link show can0 和 ethtool -S can0 的统计差异。
```

