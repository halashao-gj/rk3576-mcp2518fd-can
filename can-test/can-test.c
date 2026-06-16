#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>      /* localtime_r()、strftime()：把时间转换成 HH:MM:SS */
#include <sys/time.h>  /* gettimeofday()：获取当前时间，精确到微秒 */
/*
 * 这个程序演示 Linux 用户态如何通过 SocketCAN 操作 can0。
 *
 * SocketCAN 的使用流程可以记成 4 步：
 *   1. socket(PF_CAN, SOCK_RAW, CAN_RAW) 创建 CAN socket
 *   2. ioctl(..., SIOCGIFINDEX, ...) 根据 "can0" 查到接口编号
 *   3. bind(...) 把 socket 绑定到 can0
 *   4. read()/write() 接收或发送 struct can_frame
 *
 * 编译：
 *   gcc can-test.c -o can-test
 *
 * 使用：
 *   ./can-test recv can0
 *   ./can-test recv-id can0 123
 *   ./can-test log can0 can.log
 *   ./can-test send can0 123#11223344
 *   ./can-test send-loop can0 123#11223344 1000
 */

#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>

#include <linux/can.h>
#include <linux/can/raw.h>

/*
 * 打开并绑定一个 CAN socket。
 *
 * ifname 是 CAN 网卡名字，例如 "can0"。
 * 返回值 s 是 socket 文件描述符，后面 read/write 都用它。
 */
static int open_can_socket(const char *ifname)
{
    int s;
    struct sockaddr_can addr;
    struct ifreq ifr;

    /*
     * PF_CAN：协议族是 CAN。
     * SOCK_RAW：使用原始 CAN 帧。
     * CAN_RAW：SocketCAN 的 RAW 协议，最常用，candump/cansend 也是这一类。
     */
    s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) {
        perror("socket");
        exit(1);
    }

    /*
     * Linux 内核里网卡不只用名字识别，还会有一个接口编号 ifindex。
     * 这里先把 "can0" 放进 ifr.ifr_name，后面 ioctl 会帮我们查编号。
     */
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);

    /*
     * SIOCGIFINDEX：根据接口名获取接口编号。
     * 如果 can0 不存在，这里会失败。
     */
    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        perror("ioctl SIOCGIFINDEX");
        close(s);
        exit(1);
    }

    /*
     * sockaddr_can 描述这个 socket 要绑定到哪个 CAN 接口。
     * addr.can_family 固定填 AF_CAN。
     * addr.can_ifindex 填刚才查到的 can0 编号。
     */
    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    /*
     * bind 之后，这个 socket 就和 can0 绑定了。
     * 后面 write 就是往 can0 发，read 就是从 can0 收。
     */
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(s);
        exit(1);
    }

    return s;
}

/*
 * 把两个十六进制字符转成一个字节。
 *
 * 例如：
 *   "11" -> 0x11
 *   "A5" -> 0xA5
 */
static int hex_to_byte(const char *s)
{
    char buf[3] = {s[0], s[1], '\0'};
    return (int)strtol(buf, NULL, 16);
}

/*
 * 把命令行里的 CAN 帧字符串解析成 struct can_frame。
 *
 * frame_text 的格式类似 cansend：
 *   123#11223344
 *
 * 含义是：
 *   CAN ID = 0x123
 *   数据   = 0x11 0x22 0x33 0x44
 *
 * 这个函数只负责“解析和填充 frame”，不负责真正发送。
 * 单次发送 send_frame() 和周期发送 send_loop() 都会复用它。
 */
static void build_can_frame(const char *frame_text, struct can_frame *frame)
{
    char *sep;
    char id_buf[16];
    const char *data;
    int data_len;

    memset(frame, 0, sizeof(*frame));

    /*
     * 用 # 把 ID 和 data 分开。
     * 左边是 CAN ID，右边是数据。
     */
    sep = strchr(frame_text, '#');
    if (!sep) {
        fprintf(stderr, "format: 123#11223344\n");
        exit(1);
    }

    /*
     * 提取 # 左侧的 ID 字符串。
     * 例如 frame_text = "123#11223344"，
     * id_buf 最终就是 "123"。
     */
    memset(id_buf, 0, sizeof(id_buf));
    memcpy(id_buf, frame_text, sep - frame_text);

    /*
     * struct can_frame 是 Linux 内核定义的 classic CAN 帧结构。
     *
     * can_id  ：CAN 帧 ID，例如 0x123。
     * can_dlc ：数据长度，classic CAN 最大 8 字节。
     * data[]  ：实际数据区。
     */
    frame->can_id = strtoul(id_buf, NULL, 16);
    data = sep + 1;
    data_len = strlen(data);

    /*
     * classic CAN 一帧最多 8 字节。
     * 输入字符串每两个十六进制字符表示 1 个字节，
     * 所以 "11223344" 长度是 8 个字符，对应 4 字节。
     */
    if (data_len % 2 != 0 || data_len / 2 > 8) {
        fprintf(stderr, "classic CAN data length must be 0..8 bytes\n");
        exit(1);
    }

    frame->can_dlc = data_len / 2;

    /*
     * 把 "11223344" 拆成：
     *   frame->data[0] = 0x11
     *   frame->data[1] = 0x22
     *   frame->data[2] = 0x33
     *   frame->data[3] = 0x44
     */
    for (int i = 0; i < frame->can_dlc; i++) {
        frame->data[i] = hex_to_byte(data + i * 2);
    }
}

/*
 * 发送一帧 classic CAN 数据。
 *
 * 这个函数用于单次发送：
 *   ./can-test send can0 123#11223344
 */
static void send_frame(const char *ifname, const char *frame_text)
{
    int s;
    struct can_frame frame;

    /* 把 "123#11223344" 解析成内核认识的 struct can_frame。 */
    build_can_frame(frame_text, &frame);

    /* 打开并绑定 can0。 */
    s = open_can_socket(ifname);

    /*
     * write 一个 struct can_frame，就等于发送一帧 CAN 报文。
     * 正常情况下，write 返回值应该等于 sizeof(frame)。
     */
    if (write(s, &frame, sizeof(frame)) != sizeof(frame)) {
        perror("write");
        close(s);
        exit(1);
    }

    printf("sent %s on %s\n", frame_text, ifname);
    close(s);
}

/*
 * 周期发送 CAN 报文。
 *
 * 命令示例：
 *   ./can-test send-loop can0 123#11223344 1000
 *
 * 含义：
 *   每 1000 ms 发送一次 123#11223344。
 *
 * 和 send_frame() 不同的是：
 *   send_frame() 每次只发送一帧；
 *   send_loop() 会一直循环发送，直到按 Ctrl+C 停止。
 */
static void send_loop(const char *ifname, const char *frame_text, int interval_ms)
{
    int s;
    struct can_frame frame;
    unsigned long count = 0;

    if (interval_ms <= 0) {
        fprintf(stderr, "interval_ms must be greater than 0\n");
        exit(1);
    }

    /*
     * 周期发送时，CAN 帧内容不变，所以只需要解析一次。
     * 后面 while 循环里直接重复 write 同一个 frame。
     */
    build_can_frame(frame_text, &frame);

    /*
     * 周期发送时 socket 也只打开一次。
     * 这样比每发一帧就 open/close 一次更接近实际项目写法。
     */
    s = open_can_socket(ifname);

    printf("send-loop on %s: %s every %d ms\n", ifname, frame_text, interval_ms);

    while (1) {
        /*
         * write 一个 struct can_frame，就是发送一帧 CAN 报文。
         * 如果返回值不是 sizeof(frame)，说明发送失败或不完整。
         */
        if (write(s, &frame, sizeof(frame)) != sizeof(frame)) {
            perror("write");
            close(s);
            exit(1);
        }

        count++;
        printf("[%lu] sent %s\n", count, frame_text);
        fflush(stdout);

        /*
         * usleep 的单位是微秒。
         * interval_ms 是毫秒，所以要乘以 1000。
         */
        usleep(interval_ms * 1000);
    }
}

/*
 * 把一帧 CAN 报文格式化成一行字符串。
 *
 * recv 和 log 都需要打印：
 *   [序号] 时间戳 id=... dlc=... data=...
 *
 * 所以这里单独抽成函数，避免接收模式和日志模式各写一遍。
 */
static void format_frame_line(char *line, size_t line_size,
                              unsigned long count,
                              const struct can_frame *frame)
{
    /*
     * tv 保存当前时间：
     *   tv.tv_sec  是秒
     *   tv.tv_usec 是微秒
     */
    struct timeval tv;

    /*
     * tm_info 保存转换后的本地时间，
     * 里面有小时、分钟、秒等字段。
     */
    struct tm tm_info;

    /*
     * time_buf 用来保存格式化后的时间字符串，
     * 例如 "14:23:10"。
     */
    char time_buf[32];

    /*
     * data_buf 用来保存 CAN 数据区字符串，
     * 例如 "11 22 33 44 "。
     * classic CAN 最多 8 字节，每个字节需要 3 个字符空间：
     * 两位十六进制 + 一个空格。
     */
    char data_buf[8 * 3 + 1];
    size_t used = 0;

    memset(data_buf, 0, sizeof(data_buf));

    /* 获取当前系统时间。 */
    gettimeofday(&tv, NULL);

    /*
     * 把秒级时间戳转换成本地时间。
     * localtime_r 是线程安全版本，比 localtime 更适合写在程序里。
     */
    localtime_r(&tv.tv_sec, &tm_info);

    /*
     * 把本地时间格式化成 "小时:分钟:秒"。
     * 毫秒部分后面用 tv.tv_usec / 1000 单独打印。
     */
    strftime(time_buf, sizeof(time_buf), "%H:%M:%S", &tm_info);

    /*
     * 把 frame->data[] 转成字符串。
     * 这里加了 i < 8，是为了避免异常 DLC 导致越界访问 classic CAN 数据区。
     */
    for (int i = 0; i < frame->can_dlc && i < 8; i++) {
        used += snprintf(data_buf + used, sizeof(data_buf) - used,
                         "%02X ", frame->data[i]);
    }

    /*
     * 最终生成一整行日志。
     * 例如：
     *   [1] 22:30:01.123 id=0x123 dlc=4 data=11 22 33 44
     */
    snprintf(line, line_size, "[%lu] %s.%03ld id=0x%03X dlc=%d data=%s\n",
             count,
             time_buf,
             tv.tv_usec / 1000,
             frame->can_id & CAN_EFF_MASK,
             frame->can_dlc,
             data_buf);
}

/*
 * 循环接收 CAN 报文。
 *
 * 这个函数类似一个简化版 candump：
 *   ./can-test recv can0
 *
 * 如果 filter_enabled 为 1，就只接收指定 ID：
 *   ./can-test recv-id can0 123
 */
static void recv_frame(const char *ifname, int filter_enabled, canid_t filter_id)
{
    int s;
    struct can_frame frame;

    /*
     * count 用来统计已经收到多少帧。
     * 每成功 read 到一帧 CAN 报文，就执行 count++。
     */
    unsigned long count = 0;

    /* 打开并绑定 can0。 */
    s = open_can_socket(ifname);

    if (filter_enabled) {
        /*
         * SocketCAN 支持在内核层过滤 CAN ID。
         *
         * struct can_filter:
         *   can_id   要匹配的 CAN ID
         *   can_mask 哪些位参与比较
         *
         * 对标准帧来说，CAN_SFF_MASK 表示只比较 11 位标准 ID。
         * 设置后，内核只会把匹配 filter_id 的报文交给本程序。
         * 这样比用户态每收到一帧再 if 判断更高效，也更接近实际项目写法。
         */
        struct can_filter filter;

        filter.can_id = filter_id;
        filter.can_mask = CAN_SFF_MASK;

        if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_FILTER,
                       &filter, sizeof(filter)) < 0) {
            perror("setsockopt CAN_RAW_FILTER");
            close(s);
            exit(1);
        }

        printf("listening on %s, only id=0x%03X...\n",
               ifname, filter_id & CAN_SFF_MASK);
    } else {
        printf("listening on %s...\n", ifname);
    }

    while (1) {
        char line[256];

        /*
         * read 会阻塞等待 CAN 帧。
         * 也就是说，没有报文时程序会停在这里；
         * PCAN 或其他 CAN 节点发来报文后，read 才会返回。
         */
        int n = read(s, &frame, sizeof(frame));
        if (n < 0) {
            perror("read");
            break;
        }

        /* 每收到一帧，计数加 1。 */
        count++;

        /* 把这一帧格式化成一行字符串，然后打印到终端。 */
        format_frame_line(line, sizeof(line), count, &frame);
        fputs(line, stdout);
        fflush(stdout);
    }

    close(s);
}

/*
 * 接收 CAN 报文并保存到日志文件。
 *
 * 命令示例：
 *   ./can-test log can0 can.log
 *
 * 行为：
 *   1. 从 can0 持续接收 CAN 帧；
 *   2. 每收到一帧，同时打印到终端；
 *   3. 把同样内容追加保存到 can.log。
 */
static void log_frame(const char *ifname, const char *log_path)
{
    int s;
    FILE *log_file;
    struct can_frame frame;
    unsigned long count = 0;

    /* 打开并绑定 can0。 */
    s = open_can_socket(ifname);

    /*
     * 以追加模式打开日志文件。
     * "a" 的意思是 append：如果文件不存在就创建；如果已存在，就写到文件末尾。
     */
    log_file = fopen(log_path, "a");
    if (!log_file) {
        perror("fopen log file");
        close(s);
        exit(1);
    }

    printf("logging %s to %s...\n", ifname, log_path);

    while (1) {
        char line[256];

        /*
         * 阻塞等待 CAN 报文。
         * 收到一帧后，同时写到终端和日志文件。
         */
        int n = read(s, &frame, sizeof(frame));
        if (n < 0) {
            perror("read");
            break;
        }

        count++;

        /*
         * 这里只格式化一次 line。
         * 终端和文件写入同一个 line，确保两边看到的时间戳完全一致。
         */
        format_frame_line(line, sizeof(line), count, &frame);

        fputs(line, stdout);
        fflush(stdout);

        fputs(line, log_file);
        fflush(log_file);
    }

    fclose(log_file);
    close(s);
}

/*
 * 打印程序使用方法。
 *
 * 抽成单独函数的好处：
 *   1. main() 里不用塞一堆 fprintf；
 *   2. 参数错误时可以复用同一份帮助信息；
 *   3. 后面新增命令时，只需要在这里补一行。
 */
static void print_usage(const char *program_name)
{
    fprintf(stderr, "usage:\n");
    fprintf(stderr, "  %s recv can0\n", program_name);
    fprintf(stderr, "  %s recv-id can0 123\n", program_name);
    fprintf(stderr, "  %s log can0 can.log\n", program_name);
    fprintf(stderr, "  %s send can0 123#11223344\n", program_name);
    fprintf(stderr, "  %s send-loop can0 123#11223344 1000\n", program_name);
}

/*
 * 根据命令行参数选择具体功能。
 *
 * argc 是命令行参数数量。
 * argv 是命令行参数数组。
 *
 * 例如：
 *   ./can-test send can0 123#11223344
 *
 * 对应：
 *   argv[0] = "./can-test"
 *   argv[1] = "send"
 *   argv[2] = "can0"
 *   argv[3] = "123#11223344"
 *
 * 这个函数只负责“判断用户想执行哪个模式”，真正的业务逻辑仍然交给：
 *   recv_frame()
 *   log_frame()
 *   send_frame()
 *   send_loop()
 */
static int handle_command(int argc, char **argv)
{
    if (argc < 3) {
        print_usage(argv[0]);
        return 1;
    }

    /*
     * 根据第一个参数决定模式：
     *   recv：接收模式
     *   recv-id：只接收指定 ID
     *   log：接收并保存到日志文件
     *   send：发送模式
     *   send-loop：周期发送模式
     */
    if (strcmp(argv[1], "recv") == 0) {
        recv_frame(argv[2], 0, 0);
    } else if (strcmp(argv[1], "recv-id") == 0) {
        if (argc < 4) {
            fprintf(stderr, "missing CAN ID\n");
            fprintf(stderr, "usage: %s recv-id can0 123\n", argv[0]);
            return 1;
        }

        /*
         * argv[3] 是要过滤的 CAN ID，按十六进制解析。
         * 例如 "123" 会被解析成 0x123。
         */
        recv_frame(argv[2], 1, strtoul(argv[3], NULL, 16));

    } else if (strcmp(argv[1], "log") == 0) {
        if (argc < 4) {
            fprintf(stderr, "missing log file path\n");
            fprintf(stderr, "usage: %s log can0 can.log\n", argv[0]);
            return 1;
        }

        /*
         * argv[3] 是日志文件路径。
         * 例如 can.log 表示把接收到的 CAN 帧保存到当前目录的 can.log。
         */
        log_frame(argv[2], argv[3]);

    } else if (strcmp(argv[1], "send") == 0) {
        if (argc < 4) {
            fprintf(stderr, "missing CAN frame\n");
            fprintf(stderr, "usage: %s send can0 123#11223344\n", argv[0]);
            return 1;
        }

        send_frame(argv[2], argv[3]);

    } else if (strcmp(argv[1], "send-loop") == 0) {
        if (argc < 5) {
            fprintf(stderr, "missing CAN frame or interval_ms\n");
            fprintf(stderr, "usage: %s send-loop can0 123#11223344 1000\n", argv[0]);
            return 1;
        }

        /*
         * argv[4] 是周期，单位 ms。
         * 例如 "1000" 表示每 1000 ms 发送一次。
         */
        send_loop(argv[2], argv[3], atoi(argv[4]));
    } else {
        fprintf(stderr, "unknown mode: %s\n", argv[1]);
        return 1;
    }

    return 0;
}

int main(int argc, char **argv)
{
    /*
     * main() 保持很薄：
     *   程序启动后，把 argc/argv 交给 handle_command()；
     *   handle_command() 决定执行 recv、send、log 等具体模式。
     */
    return handle_command(argc, argv);
}
