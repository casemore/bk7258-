// READER 触摸自检 —— 在 bk_tp_driver_init() 之前跑一次，回答"IC 到底在不在总线上"
//
// 为什么需要这个：
//   tp_driver.c 把 RST/INT 引脚写成宏默认 GPIO9/GPIO6（已用 -D 覆盖），
//   I2C id 写死为 1；一旦探测失败，SDK 只打一行 "no tp sensor found!"，
//   看不出是"引脚没配好"、"I2C 没通"还是"IC 型号不对"。
//
// FT6336U 的 RSTN 低有效。规格书表 3-5 要求复位后至少等待 300ms。
// 自检结果仅描述通信状态，供电、上拉及 FPC 接触状态需在实板测量。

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
#define FT6336_THGROUP_VALUE  (0x16)
#define FT6336_CIPHER_REG     (0xA3)        // Chip_Vendor_ID
#define FT6336_LIB_VER_REG    (0xA1)
#define FT6336_FIRMWARE_REG   (0xA6)
#define FT6336_THGROUP_REG    (0x80)   // 触摸阈值，可读写，用来做回环验证

/* 厂商例程复位低电平 50ms，释放后按规格书表 3-5 等待至少 300ms。 */
#define FT6336_RST_LOW_MS     (50)
#define FT6336_RST_SETTLE_MS  (300)

#define FT6X36_I2C_TIMEOUT_MS (100)

/* 自检事务间留出间隔，便于观测总线波形。 */
#define I2C_TXN_GAP_MS        (5)

/* 失败后重新初始化控制器，再进行下一次诊断。 */
#define PROBE_ATTEMPTS        (3)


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

/* 返回码由底层驱动提供，读写链路另用阈值寄存器回读校验。 */
static bk_err_t i2c_read_reg(uint8_t dev7, uint8_t reg, uint8_t *out)
{
    i2c_mem_param_t param = {0};
    uint8_t sample = 0;

    param.dev_addr = dev7;
    param.mem_addr = reg;
    param.mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT;
    param.data = &sample;
    param.data_size = 1;
    param.timeout_ms = FT6X36_I2C_TIMEOUT_MS;

    bk_err_t err = bk_i2c_memory_read(READER_TP_I2C_ID, &param);
    if (err != BK_OK)
        return err;

    *out = sample;
    return BK_OK;
}

/* 通过写 DEV_MODE=0 探测常见地址。仅用于失败诊断。 */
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
        PAL_LOGE(TAG, "probe:   请测量 VDD、RST、SCL/SDA 电平、上拉和 FPC 连通性。");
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

static bk_err_t gpio_out_level(uint8_t pin, uint8_t level)
{
    gpio_config_t cfg = {0};
    cfg.io_mode = GPIO_OUTPUT_ENABLE;
    cfg.pull_mode = GPIO_PULL_DISABLE;
    bk_err_t err = bk_gpio_set_config(pin, &cfg);
    if (err != BK_OK)
        return err;

    return level ? bk_gpio_set_output_high(pin) : bk_gpio_set_output_low(pin);
}

/* 把已知的 I2C 错误码翻译成人话，省得每次查表。
 * 定义见 ap/include/driver/i2c_types.h（BK_ERR_I2C_BASE = -0x3300）。 */
static const char *i2c_err_name(bk_err_t err)
{
    switch (err) {
    case BK_OK:                        return "OK";
    case BK_ERR_I2C_SCL_TIMEOUT:       return "SCL_TIMEOUT（SCL 低电平超时，需检查总线波形）";
    case BK_ERR_I2C_ACK_TIMEOUT:       return "ACK_TIMEOUT（发了地址但无设备应答）";
    case BK_ERR_I2C_SM_BUS_BUSY:       return "SM_BUS_BUSY（总线忙）";
    case BK_ERR_I2C_ID_NOT_INIT:       return "ID_NOT_INIT";
    case BK_ERR_I2C_NOT_INIT:          return "NOT_INIT";
    case BK_ERR_I2C_CHECK_DEFCONFIG:   return "CHECK_DEFCONFIG";
    default:                           return "其他 I2C 错误";
    }
}

/* 重新初始化控制器及其信号量，不代表外部总线故障已恢复。 */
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

/* do_reset == false：跳过硬复位和那 300ms 等待，只做通信与 ID 自检。
 *
 * 为什么可以省：bk_tp_driver_init() 里 bk_tp_gpio_init() 本来就会复位面板
 * （RST 低 50ms → 高 → 等 100ms，随后 300ms 启动等待）。自检在它之前跑，
 * 如果再复位一次，同一块面板要被复位两遍、白等 350ms。面板从整机上电起
 * 就一直有电，此时读寄存器不需要我们再复位。
 *
 * 只有 driver_init 失败时才回头用 do_reset == true 跑一次完整诊断 ——
 * 那时候"IC 到底在不在总线上"才是要回答的问题，多花 350ms 值得。 */
static void probe_impl(bool do_reset)
{
    PAL_LOGI(TAG, "probe: I2C%d SCL=%d SDA=%d RST=%d INT=%d%s",
             (int)READER_TP_I2C_ID, PIN_TP_I2C_SCL, PIN_TP_I2C_SDA, PIN_TP_RST, PIN_TP_INT,
             do_reset ? "" : " (no reset)");

    if (do_reset) {
        // 硬复位，复位释放后进入 Active 模式（规格书 §2.3）。
        if (gpio_out_level(PIN_TP_RST, 0) != BK_OK) {
            PAL_LOGE(TAG, "probe: cannot drive RST low");
            return;
        }
        pal_delay_ms(FT6336_RST_LOW_MS);
        if (gpio_out_level(PIN_TP_RST, 1) != BK_OK) {
            PAL_LOGE(TAG, "probe: cannot drive RST high");
            return;
        }
        pal_delay_ms(FT6336_RST_SETTLE_MS);
    }

    // 自己起 I2C（SDK 的 tp 驱动稍后还会再 init 一次，这里必须干净释放）
    i2c_config_t i2c_cfg = {0};
    i2c_cfg.baud_rate = I2C_BAUD_RATE_100KHZ;
    i2c_cfg.addr_mode = I2C_ADDR_MODE_7BIT;
    if (bk_i2c_init(READER_TP_I2C_ID, &i2c_cfg) != BK_OK) {
        PAL_LOGE(TAG, "probe: bk_i2c_init(I2C%d) failed - check GPIO42/43 in usr_gpio_cfg.h",
                 (int)READER_TP_I2C_ID);
        return;
    }

    // 3) 按厂商例程选择正常工作模式，验证写事务。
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
        PAL_LOGE(TAG, "probe: 请核对复位波形、供电、上拉及接线，当前结果无法确定物理原因。");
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
        if (i2c_write_reg(FT6336_I2C_ADDR, FT6336_THGROUP_REG, FT6336_THGROUP_VALUE) != BK_OK) {
            PAL_LOGW(TAG, "probe: 回环写 0x80 失败 (%d/%d)", attempt + 1, PROBE_ATTEMPTS);
            i2c_bus_recover();
            continue;
        }
        pal_delay_ms(I2C_TXN_GAP_MS);

        uint8_t rb = 0;
        if (i2c_read_reg(FT6336_I2C_ADDR, FT6336_THGROUP_REG, &rb) == BK_OK) {
            PAL_LOGI(TAG, "probe: 回环测试 0x80 = 0x%02x（写入 0x16）%s",
                     rb, (rb == 0x16) ? " → 读写都通！" : " → 读到的不是写进去的值");
            if (rb == FT6336_THGROUP_VALUE) {
                loop_ok = 1;
                break;
            }
        }
        PAL_LOGW(TAG, "probe: 回环校验失败 (%d/%d)，复位控制器重试",
                 attempt + 1, PROBE_ATTEMPTS);
        i2c_bus_recover();
    }

    if (!loop_ok) {
        PAL_LOGE(TAG, "probe: 阈值寄存器写入/回读校验失败，尚未确认读写链路正常。");
        PAL_LOGE(TAG, "probe: 需结合 I2C 返回码和实测波形定位原因。");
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
        PAL_LOGI(TAG, "probe: 读写校验通过，SDK 将继续按 CIPHER/LIB_VER 识别芯片");
    } else {
        PAL_LOGW(TAG, "probe: 回环测试过了，但 ID 寄存器读不到 —— 寄存器映射可能不同，"
                      "需要按实际型号核对");
    }

    bk_i2c_deinit(READER_TP_I2C_ID);
}

/* 开机路径：不复位，省掉 350ms。通信正常时由 SDK 驱动完成唯一一次复位；
 * 探测本身失败（或 driver_init 之后仍失败）时再由调用方走完整诊断。 */
void reader_touch_probe(void)
{
    if (PIN_TP_RST < 0 || PIN_TP_INT < 0) {
        PAL_LOGW(TAG, "TP pins unset (RST=%d INT=%d); skipping probe",
                 PIN_TP_RST, PIN_TP_INT);
        return;
    }

    probe_impl(false);
}

/* 完整诊断：先硬复位再读 ID。只在快速自检/驱动初始化失败后调用。 */
void reader_touch_probe_full(void)
{
    if (PIN_TP_RST < 0 || PIN_TP_INT < 0) {
        PAL_LOGW(TAG, "TP pins unset (RST=%d INT=%d); skipping probe",
                 PIN_TP_RST, PIN_TP_INT);
        return;
    }

    probe_impl(true);
}

