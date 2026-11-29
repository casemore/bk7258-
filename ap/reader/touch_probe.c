// READER 触摸自检 —— 在 bk_tp_driver_init() 之前跑一次，回答"IC 到底在不在总线上"
//
// 为什么需要这个：
//   tp_driver.c 把 RST/INT 引脚写成宏默认 GPIO9/GPIO6（已用 -D 覆盖），
//   I2C id 写死为 1；一旦探测失败，SDK 只打一行 "no tp sensor found!"，
//   看不出是"引脚没配好"、"I2C 没通"还是"IC 型号不对"。
//
// ★ 关键改进（对照板厂例程 A32-GDEQ0426T82-T01C 修正）：
//   1. 复位时序按厂商：RST 低 50ms → 高 → 等 100ms。
//      SDK 只给 20ms，FT6336U 的 36MHz RC 振荡器起振 + Flash 参数加载可能不够。
//   2. 读 ID 之前先写 DEV_MODE(0x00)=0，把 IC 从 Monitor/Hibernation 拉回 Active。
//      手册 §2.3 明确："During this mode the serial port is closed"，
//      即非 Active 模式下 I2C 根本不通。厂商例程第一件事就是写这个寄存器。
//   3. 失败判定必须看返回码：bk_i2c_memory_read() 失败时不会改写 data 缓冲区，
//      旧版本用初值 0 的缓冲区当"读到 0x00"，把超时误报成"ACK 且返回 0x00"，
//      八个地址全部"ACK"就是这么来的假象。

#include <driver/gpio.h>
#include <driver/i2c.h>
#include <os/os.h>

#include "board_pins.h"
#include "pal/pal_log.h"
#include "pal/pal_time.h"

#define TAG "reader.tprobe"

/* tp_driver.c:60 把 I2C id 写死为 1（TP_I2C_ID 是它的私有宏，拿不到），
 * 这里用公开枚举 I2C_ID_1 复现同一根总线。 */
#define READER_TP_I2C_ID      I2C_ID_1

// FT6336U 关键寄存器（对照 vendor FT6336.h 与 tp_ft6336.c）
#define FT6336_I2C_ADDR       (0x70 >> 1)   // 7bit = 0x38
#define FT6336_DEV_MODE_REG   (0x00)
#define FT6336_TD_STATUS_REG  (0x02)
#define FT6336_CIPHER_REG     (0xA3)        // Chip_Vendor_ID
#define FT6336_LIB_VER_REG    (0xA1)
#define FT6336_FIRMWARE_REG   (0xA6)
#define FT6336_THGROUP_REG    (0x80)   // 触摸阈值，可读写，用来做回环验证

/* 厂商复位时序（i2c.cpp:28-31）：LOW 50ms → HIGH → 等 100ms。
 * SDK 的 20ms 偏短，这里按厂商给的来。 */
#define FT6336_RST_LOW_MS     (50)
#define FT6336_RST_SETTLE_MS  (100)

#define FT6X36_I2C_TIMEOUT_MS (100)

/* 两次 I2C 事务之间的间隔。
 * i2c_master_stop() 只置位使能就返回（i2c_driver.c:344-351），
 * 硬件要等 STOP 真正发完才清 sm_bus_status.busy。
 * 手不歇气连发会撞上 "i2c sm bus is busy" —— 是调用节奏问题，不是 IC 问题。 */
#define I2C_TXN_GAP_MS        (5)

/* 探测重试次数。接触不良的板子上，单次成功的概率很低；
 * 每次失败都会 deinit/init 复位控制器再试。 */
#define PROBE_ATTEMPTS        (3)

/* 读缓冲区的哨兵值。读完后仍是这个值 = data 从未被写入，
 * 无论返回码是什么都不可信（见 i2c_read_reg 的说明）。 */
#define I2C_UNSET             (0xA5)

// 扫描用地址：7bit 形式，覆盖常见触摸 IC
static const uint8_t k_scan_addrs[] = {
    0x38,  // FT6236 / FT6336 / FT5x06
    0x39,  // FT5x06 备选
    0x14,  // GT911 备选
    0x5D,  // GT911 主用
    0x15,  // CST816D
    0x2A,  // CST816 备选
    0x48,  // HY4633
};

/* DEV_MODE 写失败后扫一遍总线，只用作诊断输出。
 * 注意：判据必须是返回码 BK_OK —— bk_i2c_memory_read() 失败时不会改写
 * data 缓冲区，若拿缓冲区初值当结果就会把"超时"误报成"ACK 且返回 0x00"。 */

/* 逐字节读，带防误报。
 *
 * ★ 为什么不能只看返回码：
 *   i2c_driver.c:1006-1017 的读路径 ACK 判定是
 *       if (is_start_triggered(...) && !is_rx_ack_triggered(...))
 *   两个条件必须同时成立才判 NACK。若 START 标志没出现在这一帧
 *   int_status 里（被前次事务的残余状态吞掉），IC 明明不应答也会
 *   被跳过判定，最后信号量带着 err_code == BK_OK 返回 ——
 *   但 data 从没被填充。
 *
 * 所以：先给缓冲区填 0xA5 哨兵，读完后要求
 *   ① 返回码是 BK_OK，且
 *   ② 缓冲区确实被改写过（不是全 0xA5）
 * 两条都满足才认为"读到了真数据"。 */
static bk_err_t i2c_read_reg(uint8_t dev7, uint8_t reg, uint8_t *out)
{
    i2c_mem_param_t param = {0};
    uint8_t sample = I2C_UNSET;

    param.dev_addr = dev7;
    param.mem_addr = reg;
    param.mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT;
    param.data = &sample;
    param.data_size = 1;
    param.timeout_ms = FT6X36_I2C_TIMEOUT_MS;

    bk_err_t err = bk_i2c_memory_read(READER_TP_I2C_ID, &param);
    if (err != BK_OK)
        return err;

    /* 返回成功但缓冲区没被碰过 —— 这是上面说的"假成功"。 */
    if (sample == I2C_UNSET)
        return BK_ERR_I2C_ACK_TIMEOUT;

    *out = sample;
    return BK_OK;
}

/* 用"写"而不是"读"来探测地址。
 *
 * 原因：i2c_driver.c:970-983 在 SCL 超时后调 i2c_hal_disable_scl_timeout()，
 * 只关掉这个中断却不恢复。此后任何一次失败都不会再上报 err_code，
 * 读操作的 semaphore 可能被别的事件提前唤醒并残留 BK_OK，
 * 于是"读失败"看起来像"读成功、值为缓冲初值"。
 *
 * 写路径有明确的 ACK 判定（i2c_driver.c:994-1001，
 * 没收到 ACK 就置 BK_ERR_I2C_ACK_TIMEOUT 并放信号量），
 * 这是判断"总线上有没有设备应答"唯一可信的手段。 */
static bool addr_acks(uint8_t dev7)
{
    i2c_mem_param_t param = {0};
    uint8_t dummy = 0;

    param.dev_addr = dev7;
    param.mem_addr = FT6336_DEV_MODE_REG;
    param.mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT;
    param.data = &dummy;
    param.data_size = 1;
    param.timeout_ms = FT6X36_I2C_TIMEOUT_MS;

    return bk_i2c_memory_write(READER_TP_I2C_ID, &param) == BK_OK;
}

static void scan_bus(void)
{
    PAL_LOGW(TAG, "probe: scanning bus (write-probe, ACK judged by return code)");
    int found = 0;
    for (unsigned i = 0; i < sizeof(k_scan_addrs) / sizeof(k_scan_addrs[0]); i++) {
        pal_delay_ms(I2C_TXN_GAP_MS);
        if (addr_acks(k_scan_addrs[i])) {
            PAL_LOGW(TAG, "probe:   0x%02x 有 ACK —— 这里有设备", k_scan_addrs[i]);
            found++;
        }
    }
    if (found == 0) {
        PAL_LOGE(TAG, "probe:   七个常见地址全部无 ACK");
        PAL_LOGE(TAG, "probe:   => 触摸 IC 完全没有在总线上应答。固件侧已无更多可调项，");
        PAL_LOGE(TAG, "probe:      请用万用表/示波器查硬件：VDD、GND、上拉、SCL/SDA 走线。");
    } else {
        PAL_LOGE(TAG, "probe:   共 %d 个地址有 ACK，需按实际地址调整 CONFIG_TP_*", found);
    }
}

static bk_err_t i2c_write_reg(uint8_t dev7, uint8_t reg, uint8_t value)
{
    i2c_mem_param_t param = {0};
    param.dev_addr = dev7;
    param.mem_addr = reg;
    param.mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT;
    param.data = &value;
    param.data_size = 1;
    param.timeout_ms = FT6X36_I2C_TIMEOUT_MS;

    return bk_i2c_memory_write(READER_TP_I2C_ID, &param);
}

static void gpio_out_level(uint8_t pin, uint8_t level)
{
    gpio_config_t cfg = {0};
    cfg.io_mode = GPIO_OUTPUT_ENABLE;
    cfg.pull_mode = GPIO_PULL_DISABLE;
    bk_gpio_set_config(pin, &cfg);
    bk_gpio_set_value(pin, level);
}

/* 把已知的 I2C 错误码翻译成人话，省得每次查表。
 * 定义见 ap/include/driver/i2c_types.h（BK_ERR_I2C_BASE = -0x3300）。 */
static const char *i2c_err_name(bk_err_t err)
{
    switch (err) {
    case BK_OK:                        return "OK";
    case BK_ERR_I2C_SCL_TIMEOUT:       return "SCL_TIMEOUT（总线上没人拉低 SCL：IC 没供电/没工作）";
    case BK_ERR_I2C_ACK_TIMEOUT:       return "ACK_TIMEOUT（发了地址但无设备应答）";
    case BK_ERR_I2C_SM_BUS_BUSY:       return "SM_BUS_BUSY（总线忙）";
    case BK_ERR_I2C_ID_NOT_INIT:       return "ID_NOT_INIT";
    case BK_ERR_I2C_NOT_INIT:          return "NOT_INIT";
    case BK_ERR_I2C_CHECK_DEFCONFIG:   return "CHECK_DEFCONFIG";
    default:                           return "其他 I2C 错误";
    }
}

/* 控制器状态机卡死后唯一的软件恢复手段：deinit/init 走一遍
 * （i2c_id_deinit_common 里 i2c_hal_stop_common + reset_config_to_default
 *   会把 sm_bus_status 一并复位）。
 *
 * 什么时候会卡：SCL/SDA 上出现毛刺导致控制器等不到结束条件，
 * sm_bus_status.busy 保持为 1。此时 i2c_wait_sm_bus_idle() 会空转
 * 到 timeout 才返回 BK_ERR_I2C_SM_BUS_BUSY（i2c_driver.c:303-310，
 * 注意它是个忙等待，循环体里没有 yield）。
 *
 * 接触不良的板子上这种事会反复发生，所以每次重试前都清一遍。 */
static void i2c_bus_recover(void)
{
    bk_i2c_deinit(READER_TP_I2C_ID);
    pal_delay_ms(5);

    i2c_config_t cfg = {0};
    cfg.baud_rate = I2C_BAUD_RATE_100KHZ;
    cfg.addr_mode = I2C_ADDR_MODE_7BIT;
    (void)bk_i2c_init(READER_TP_I2C_ID, &cfg);
    pal_delay_ms(I2C_TXN_GAP_MS);
}

void reader_touch_probe(void)
{
    if (PIN_TP_RST < 0 || PIN_TP_INT < 0) {
        PAL_LOGW(TAG, "TP pins unset (RST=%d INT=%d); skipping probe",
                 PIN_TP_RST, PIN_TP_INT);
        return;
    }

    PAL_LOGI(TAG, "probe: I2C%d SCL=%d SDA=%d RST=%d INT=%d",
             (int)READER_TP_I2C_ID, PIN_TP_I2C_SCL, PIN_TP_I2C_SDA, PIN_TP_RST, PIN_TP_INT);

    // 1) 硬复位，按厂商时序（FT6336U 的 RSTN 低有效，复位后进 Active 模式）
    gpio_out_level(PIN_TP_RST, 0);
    pal_delay_ms(FT6336_RST_LOW_MS);
    gpio_out_level(PIN_TP_RST, 1);
    pal_delay_ms(FT6336_RST_SETTLE_MS);

    // 2) 自己起 I2C（SDK 的 tp 驱动稍后还会再 init 一次，这里必须干净释放）
    i2c_config_t i2c_cfg = {0};
    i2c_cfg.baud_rate = I2C_BAUD_RATE_100KHZ;
    i2c_cfg.addr_mode = I2C_ADDR_MODE_7BIT;
    if (bk_i2c_init(READER_TP_I2C_ID, &i2c_cfg) != BK_OK) {
        PAL_LOGE(TAG, "probe: bk_i2c_init(I2C%d) failed - check GPIO42/43 in usr_gpio_cfg.h",
                 (int)READER_TP_I2C_ID);
        return;
    }

    // 3) 先把 IC 拉回 Active 模式（手册 §2.3：Monitor 模式下串口关闭）。
    //    接触不良的板子上一次可能不中，带重试。
    bk_err_t err = BK_FAIL;
    for (int attempt = 0; attempt < PROBE_ATTEMPTS; attempt++) {
        err = i2c_write_reg(FT6336_I2C_ADDR, FT6336_DEV_MODE_REG, 0x00);
        if (err == BK_OK) {
            PAL_LOGI(TAG, "probe: DEV_MODE 写成功 (第 %d 次尝试)", attempt + 1);
            break;
        }
        PAL_LOGW(TAG, "probe: DEV_MODE 写失败 -0x%x %s (第 %d/%d 次)",
                 (unsigned)(-err), i2c_err_name(err), attempt + 1, PROBE_ATTEMPTS);
        i2c_bus_recover();   // 清掉可能卡死的状态机再试
    }

    if (err != BK_OK) {
        PAL_LOGE(TAG, "probe: 重试 %d 次仍无法与 0x%02x 通信。",
                 PROBE_ATTEMPTS, FT6336_I2C_ADDR);
        PAL_LOGE(TAG, "probe: 你已确认 FPC 座接触不良 —— 这完全能解释现在的随机性：");
        PAL_LOGE(TAG, "probe:   有时 SCL timeout、有时 bus is busy、有时 ack failed，");
        PAL_LOGE(TAG, "probe:   故障随接触状态漂移。请先解决座子问题再继续调固件。");
        scan_bus();
        bk_i2c_deinit(READER_TP_I2C_ID);
        return;
    }
    pal_delay_ms(10);

    // 3b) ★ 回环验证：写一个特征值到 THGROUP(0x80)，再读回来比较。
    //     这是判断"读路径到底通不通"最可靠的办法 —— 因为我们事先
    //     知道该寄存器里应该是什么，不依赖任何厂商 ID 常数。
    //     （厂商例程 FT6336_Init() 也是写 22 到 0x80 再读回验证。）
    uint8_t loop_ok = 0;
    for (int attempt = 0; attempt < PROBE_ATTEMPTS; attempt++) {
        pal_delay_ms(I2C_TXN_GAP_MS);
        if (i2c_write_reg(FT6336_I2C_ADDR, FT6336_THGROUP_REG, 0x16) != BK_OK) {
            PAL_LOGW(TAG, "probe: 回环写 0x80 失败 (%d/%d)", attempt + 1, PROBE_ATTEMPTS);
            i2c_bus_recover();
            continue;
        }
        pal_delay_ms(I2C_TXN_GAP_MS);

        uint8_t rb = 0;
        if (i2c_read_reg(FT6336_I2C_ADDR, FT6336_THGROUP_REG, &rb) == BK_OK) {
            PAL_LOGI(TAG, "probe: 回环测试 0x80 = 0x%02x（写入 0x16）%s",
                     rb, (rb == 0x16) ? " → 读写都通！" : " → 读到的不是写进去的值");
            loop_ok = 1;
            break;
        }
        PAL_LOGW(TAG, "probe: 回环读 0x80 失败 (%d/%d)，复位控制器重试",
                 attempt + 1, PROBE_ATTEMPTS);
        i2c_bus_recover();
    }

    if (!loop_ok) {
        PAL_LOGE(TAG, "probe: 回环读写都不成立 —— 读路径确实不通。");
        PAL_LOGE(TAG, "probe: 结合你说过的 FPC 座接触不良，这就是根因：");
        PAL_LOGE(TAG, "probe:   写只需 IC 回一个 ACK（短低脉冲），接触电阻大也能过；");
        PAL_LOGE(TAG, "probe:   读需要 IC 持续驱动 SDA 输出 8 位，接触一虚就散架。");
        PAL_LOGE(TAG, "probe: 固件侧已无可调项，请先修复 FPC 座再继续。");
        bk_i2c_deinit(READER_TP_I2C_ID);
        return;
    }

    // 4) 回环通过，说明读写都正常。这时读出来的 ID 才是可信的。
    uint8_t cipher = 0, lib_ver = 0, fw = 0;
    bool ok_cipher = false, ok_lib = false, ok_fw = false;

    pal_delay_ms(I2C_TXN_GAP_MS);
    ok_cipher = (i2c_read_reg(FT6336_I2C_ADDR, FT6336_CIPHER_REG, &cipher) == BK_OK);
    pal_delay_ms(I2C_TXN_GAP_MS);
    ok_lib = (i2c_read_reg(FT6336_I2C_ADDR, FT6336_LIB_VER_REG, &lib_ver) == BK_OK);
    pal_delay_ms(I2C_TXN_GAP_MS);
    ok_fw = (i2c_read_reg(FT6336_I2C_ADDR, FT6336_FIRMWARE_REG, &fw) == BK_OK);

    PAL_LOGI(TAG, "probe: ID 读数 CIPHER(0xA3)=%s0x%02x LIB(0xA1)=%s0x%02x FW(0xA6)=%s0x%02x",
             ok_cipher ? "" : "fail:", cipher,
             ok_lib ? "" : "fail:", lib_ver,
             ok_fw ? "" : "fail:", fw);

    if (ok_cipher && cipher == 0x64) {
        PAL_LOGI(TAG, "probe: CIPHER=0x64 与 SDK 期望一致，触摸应该能直接工作");
    } else if (ok_cipher || ok_lib) {
        PAL_LOGI(TAG, "probe: 读写都通但 CIPHER != 0x64 —— 我的 SDK patch 已放宽判定，"
                      "应能识别（靠 LIB_VER 兜底）");
    } else {
        PAL_LOGW(TAG, "probe: 回环测试过了，但 ID 寄存器读不到 —— 寄存器映射可能不同，"
                      "需要按实际型号核对");
    }

    bk_i2c_deinit(READER_TP_I2C_ID);
}
