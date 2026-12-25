/**
 * @file app_menu_test.c
 * @brief 声明式多级菜单示例（EC11 硬件编码器 + 128x64 OLED）——ADC 策略实验室
 * @details 在原有菜单框架上，把监控页替换为 ADC1 策略监控页：
 *          - 实时显示当前 ADC 策略、最新原始值/电压、可用/丢弃/累计样本；
 *          - ADC Mode 单击循环 8 个策略（Poll/Int/Ring/Double/Single/Inj/Dual/Tim）；
 *          - Drain 开关控制是否消费样本（关掉可观察缓冲满/覆盖丢弃）；
 *          - Demo 顺序切换 8 个策略并各做一次自检，结果 8 位掩码显示；
 *          - Echo / Vofa Plot 互斥，Flush / SelfTest / Clr Stats 便于板级验证；
 *          监控页沿用快照 memcmp + 100 ms 节流刷新。
 * @version 9.0 (ADC strategy lab)
 */

#include "app_menu_test.h"
#include "bsp_includes.h"

#include <stdio.h>

/* ===================== 绑定到菜单的业务参数 ===================== */
static bool    s_led_on      = false;
static int32_t s_contrast    = 207;    /* SSD1306 默认对比度 0xCF */
static bool    s_disp_invert = false;
static bool    s_disp_flip   = false;
static bool    s_wrap_scroll = false;
static int32_t s_anim_mode   = 0;      /* 0:OFF, 1:FAST, 2:SMOOTH */
static uint32_t s_click_cnt  = 0;
static bool    s_echo_on     = false;   /* 默认关闭，避免回显文本混入 VOFA+ FireWater 帧 */
static bool    s_vofa_on     = (VOFA_PLOT_DEFAULT_ENABLED != 0U);
static bool    s_drain_on    = true;    /* 默认消费 ADC 样本 */

static const char *const k_anim_opts[] = { "OFF", "FAST", "SLOW" };
static const char *const k_adc_mode_opts[] = {
    "Poll", "Int", "Ring", "Double", "Single", "Inj", "Dual", "Tim"
};

/* ===================== Run Demo Test 状态机（SWD 可读） ===================== */
volatile AppMenuDemo_Status_t g_menu_demo;

#define MENU_DEMO_STAGE_MS    1200U   /* 每策略阶段保持时间，8 段约 9.6 s */
#define MENU_DEMO_RESTORE_MS  150U    /* 恢复后等待一个可观测窗口 */
#define MENU_DEMO_TIMEOUT_MS  800U    /* 异步切换超时保护 */

typedef enum
{
    DEMO_PHASE_IDLE = 0,
    DEMO_PHASE_WAIT,
    DEMO_PHASE_HOLD,
    DEMO_PHASE_RESTORE,
} menu_demo_phase_t;

static uint8_t  s_demo_phase = (uint8_t)DEMO_PHASE_IDLE;
static uint8_t  s_demo_target = (uint8_t)ADC_MODE_POLL;
static uint32_t s_demo_t0;
static uint32_t s_demo_hold_t0;
static uint32_t s_demo_restore_t0;

static const uint8_t k_demo_modes[APP_MENU_DEMO_STAGES] = {
    (uint8_t)ADC_MODE_POLL,
    (uint8_t)ADC_MODE_INT,
    (uint8_t)ADC_MODE_RING,
    (uint8_t)ADC_MODE_DOUBLE,
    (uint8_t)ADC_MODE_SINGLE,
    (uint8_t)ADC_MODE_INJECTED,
    (uint8_t)ADC_MODE_DUAL,
    (uint8_t)ADC_MODE_TIM,
};

/* ===================== 硬件回调（参数变化时自动触发） ===================== */
static void on_led_change(bool on)
{
    if (on) LL_GPIO_ResetOutputPin(led_GPIO_Port, led_Pin);
    else    LL_GPIO_SetOutputPin(led_GPIO_Port, led_Pin);
}

static void on_contrast_change(int32_t val)
{
    OLED_PortWriteCmd(0x81U);
    OLED_PortWriteCmd((uint8_t)val);
}

static void on_invert_change(bool on)
{
    OLED_PortWriteCmd(on ? 0xA7U : 0xA6U);
}

static void on_flip_change(bool on)
{
    OLED_PortWriteCmd(on ? 0xA0U : 0xA1U);
    OLED_PortWriteCmd(on ? 0xC0U : 0xC8U);
}

static void on_wrap_change(bool on)
{
    MenuDisplay *disp = (MenuDisplay *)menu_hal_get_display();
    if (disp != NULL) disp->cfg.wrap_scroll = on;
}

static void on_anim_change(int32_t mode)
{
    static const float speeds[] = { 1.0f, 0.40f, 0.20f };
    MenuDisplay *disp = (MenuDisplay *)menu_hal_get_display();
    if (disp != NULL && mode >= 0 && mode < 3)
        disp->cfg.anim_speed = speeds[mode];
}

static void on_reset_enc(void)    { EC11_Reset(); }
static void on_reset_clicks(void) { s_click_cnt = 0; }
static void on_clear_i2c(void)    { OLED_ClearError(&g_oled); }

static int32_t get_uptime(void) { return (int32_t)(GetTick_ms() / 1000U); }
static int32_t get_steps(void)  { return EC11_GetSteps(); }
static int32_t get_raw(void)    { return EC11_GetCount(); }
static int32_t get_clicks(void) { return (int32_t)s_click_cnt; }
static int32_t get_i2c_err(void){ return (int32_t)OLED_GetError(&g_oled); }

/* ===================== ADC 策略应用操作 ===================== */
static void on_echo_change(bool on)
{
    App_USART_Test_SetEcho(on ? 1U : 0U);
    /* 回显与 VOFA+ FireWater 波形互斥：开 Echo 自动停 Vofa Plot，避免回显文本污染曲线 */
    if (on && VofaPlot_IsEnabled()) {
        s_vofa_on = false;
        VofaPlot_SetEnabled(0U);
        menu_mark_dirty();
    }
}

static void on_vofa_change(bool on)
{
    VofaPlot_SetEnabled(on ? 1U : 0U);
    /* 开 VOFA+ 数据流时自动关 Echo，一个开关即可切换两种验证模式 */
    if (on && g_usart_test.echo_enabled != 0U) {
        s_echo_on = false;
        App_USART_Test_SetEcho(0U);
        menu_mark_dirty();
    }
}

static void on_drain_change(bool on)
{
    App_ADC_Test_SetConsume(on ? 1U : 0U);
    menu_mark_dirty();
}

static void on_selftest(void)
{
    (void)App_ADC_Test_RunSelfTest();
    menu_mark_dirty();
}

static void on_clear_stats(void)
{
    App_ADC_Test_ClearStats();
    menu_mark_dirty();
}

static void on_flush_rx(void)
{
    App_ADC_Test_Flush();
    menu_mark_dirty();
}

/** @brief 当前实际生效 ADC 策略（直接读取策略工厂活动表） */
static uint8_t adc_mode_current(void)
{
    const adc_buf_strategy_t *cur = adc_strategy_current();

    if (cur == NULL || cur->mode >= (uint8_t)ADC_MODE_COUNT) {
        return (uint8_t)ADC_MODE_RING;
    }
    return cur->mode;
}

/* ADC Mode 异步切换完成后强制 OLED 刷新一次（不受节流/Echo 让路阻塞） */
static uint8_t s_adc_mode_refresh_pending = 0U;

/** @brief 菜单选择 ADC 策略：只写请求邮箱，真正切换由主循环 adc_strategy_task() 执行 */
static void on_adc_mode_cycle(void)
{
    uint8_t next = (uint8_t)((adc_mode_current() + 1U) % ADC_MODE_COUNT);

    adc_strategy_request((adc_buf_mode_t)next);
    s_adc_mode_refresh_pending = 1U;
    menu_mark_dirty();
}

static const char *get_adc_mode_text(void)
{
    return k_adc_mode_opts[adc_mode_current()];
}

/* ===================== OLED 监控/演示文本与操作 ===================== */
static const char *strategy_short_name(void)
{
    switch (adc_mode_current())
    {
    case ADC_MODE_POLL:     return "POLL";
    case ADC_MODE_INT:      return "INT";
    case ADC_MODE_RING:     return "RING";
    case ADC_MODE_DOUBLE:   return "DBL";
    case ADC_MODE_SINGLE:   return "SGL";
    case ADC_MODE_INJECTED: return "INJ";
    case ADC_MODE_DUAL:     return "DUAL";
    case ADC_MODE_TIM:      return "TIM";
    default:                return "RING";
    }
}

static const char *get_test_text(void)
{
    if (g_adc_test.selftest_done == 0U) return "IDLE";
    return (g_adc_test.selftest_pass != 0U) ? "PASS" : "FAIL";
}

/** @brief 顶行同屏摘要：策略 + 模式 + 最近一次自检 */
static const char *get_summary_text(void)
{
    static char buf[16];
    const char *mode = (g_usart_test.echo_enabled != 0U) ? "ECHO"
                     : (VofaPlot_IsEnabled() != 0U)       ? "VOFA"
                                                          : "OFF";
    (void)snprintf(buf, sizeof(buf), "%s %s %s",
                   strategy_short_name(), mode, get_test_text());
    return buf;
}

/** @brief ADC 最新值行：R<raw> V<mv> */
static const char *get_adc_value_text(void)
{
    static char buf[16];
    adc_strategy_stats_t st = {0};

    adc_strategy_get_stats(&st);
    (void)snprintf(buf, sizeof(buf), "R%u V%u",
                   (unsigned)st.latest_raw, (unsigned)st.latest_mv);
    return buf;
}

/** @brief 同屏统计行：U=available D=dropped */
static const char *get_stats_text(void)
{
    static char buf[16];
    adc_strategy_stats_t st = {0};

    adc_strategy_get_stats(&st);
    (void)snprintf(buf, sizeof(buf), "U%u D%lu",
                   (unsigned)st.available, (unsigned long)st.samples_dropped);
    return buf;
}

static const char *get_demo_text(void)
{
    static const char *const names[] = { "IDLE", "RUN", "PASS", "FAIL", "CANCEL" };
    uint8_t r = g_menu_demo.result;

    return (r < (uint8_t)(sizeof(names) / sizeof(names[0]))) ? names[r] : "?";
}

/** @brief 演示结果第一行：P:O I:O R:O D:O（bit0..bit3） */
static const char *get_demo_items_text0(void)
{
    static char buf[20];
    char item[4];
    const uint8_t bit[4] = { 0x01U, 0x02U, 0x04U, 0x08U };

    for (uint8_t i = 0U; i < 4U; i++)
    {
        if ((g_menu_demo.fail_mask & bit[i]) != 0U)
            item[i] = 'E';
        else if ((g_menu_demo.done_mask & bit[i]) != 0U)
            item[i] = 'O';
        else if (g_menu_demo.active != 0U &&
                 g_menu_demo.cancelled == 0U &&
                 g_menu_demo.stage == (uint8_t)(i + 1U))
            item[i] = '.';
        else
            item[i] = '-';
    }
    (void)snprintf(buf, sizeof(buf), "P:%c I:%c R:%c D:%c",
                   item[0], item[1], item[2], item[3]);
    return buf;
}

/** @brief 演示结果第二行：S:O J:O U:O T:O（bit4..bit7） */
static const char *get_demo_items_text1(void)
{
    static char buf[20];
    char item[4];
    const uint8_t bit[4] = { 0x10U, 0x20U, 0x40U, 0x80U };

    for (uint8_t i = 0U; i < 4U; i++)
    {
        if ((g_menu_demo.fail_mask & bit[i]) != 0U)
            item[i] = 'E';
        else if ((g_menu_demo.done_mask & bit[i]) != 0U)
            item[i] = 'O';
        else if (g_menu_demo.active != 0U &&
                 g_menu_demo.cancelled == 0U &&
                 g_menu_demo.stage == (uint8_t)(i + 5U))
            item[i] = '.';
        else
            item[i] = '-';
    }
    (void)snprintf(buf, sizeof(buf), "S:%c J:%c U:%c T:%c",
                   item[0], item[1], item[2], item[3]);
    return buf;
}

static void demo_restore_start(void)
{
    adc_strategy_request((adc_buf_mode_t)g_menu_demo.saved_mode);
    s_demo_phase = (uint8_t)DEMO_PHASE_RESTORE;
    s_demo_restore_t0 = GetTick_ms();
    menu_mark_dirty();
}

static void demo_start_stage(uint8_t idx)
{
    g_menu_demo.stage = (uint8_t)(idx + 1U);
    s_demo_target = k_demo_modes[idx];
    adc_strategy_request((adc_buf_mode_t)s_demo_target);
    s_demo_phase = (uint8_t)DEMO_PHASE_WAIT;
    s_demo_t0 = GetTick_ms();
    menu_mark_dirty();
}

static void demo_begin(void)
{
    g_menu_demo.saved_mode = g_adc_strategy_mode;
    g_menu_demo.done_mask = 0U;
    g_menu_demo.fail_mask = 0U;
    g_menu_demo.cancelled = 0U;
    g_menu_demo.stage    = 0U;
    g_menu_demo.active   = 1U;
    g_menu_demo.result   = APP_MENU_DEMO_RES_RUN;
    g_menu_demo.runs++;
    VofaPlot_SetEnabled(1U);
    App_USART_Test_SetEcho(0U);
    s_vofa_on = true;
    s_echo_on = false;
    demo_start_stage(0U);
}

static void on_demo_action(void)
{
    if (g_menu_demo.active != 0U)
    {
        if (g_menu_demo.cancelled == 0U)
        {
            g_menu_demo.cancelled = 1U;
            g_menu_demo.result = APP_MENU_DEMO_RES_CANCEL;
            demo_restore_start();
        }
        return;
    }
    demo_begin();
}

static void demo_finish(uint8_t result)
{
    g_menu_demo.active = 0U;
    g_menu_demo.stage = 0U;
    g_menu_demo.result = result;
    s_demo_phase = (uint8_t)DEMO_PHASE_IDLE;
    if (result == APP_MENU_DEMO_RES_PASS)        g_menu_demo.passes++;
    else if (result == APP_MENU_DEMO_RES_FAIL)   g_menu_demo.fails++;
    else if (result == APP_MENU_DEMO_RES_CANCEL) g_menu_demo.cancels++;
    menu_mark_dirty();
}

static void menu_demo_task(uint32_t now)
{
    uint8_t idx;
    uint8_t ok;
    const adc_buf_strategy_t *cur;

    if (g_menu_demo.active == 0U) return;

    switch ((menu_demo_phase_t)s_demo_phase)
    {
    case DEMO_PHASE_WAIT:
        if (g_adc_strategy_mode == s_demo_target &&
            g_adc_strategy_req == (uint8_t)ADC_MODE_NONE)
        {
            ok = (g_adc_strategy_last_result != 0U) ? 1U : 0U;
            cur = adc_strategy_current();
            if (cur == NULL || cur->mode != s_demo_target) ok = 0U;
            if (ok != 0U && App_ADC_Test_RunSelfTest() == 0U) ok = 0U;

            idx = (uint8_t)(g_menu_demo.stage - 1U);
            if (idx < APP_MENU_DEMO_STAGES)
            {
                if (ok != 0U) g_menu_demo.done_mask |= (uint8_t)(1U << idx);
                else          g_menu_demo.fail_mask |= (uint8_t)(1U << idx);
            }
            s_demo_phase = (uint8_t)DEMO_PHASE_HOLD;
            s_demo_hold_t0 = now;
            menu_mark_dirty();
        }
        else if ((now - s_demo_t0) >= MENU_DEMO_TIMEOUT_MS)
        {
            idx = (uint8_t)(g_menu_demo.stage - 1U);
            if (idx < APP_MENU_DEMO_STAGES)
                g_menu_demo.fail_mask |= (uint8_t)(1U << idx);
            s_demo_phase = (uint8_t)DEMO_PHASE_HOLD;
            s_demo_hold_t0 = now;
            menu_mark_dirty();
        }
        break;

    case DEMO_PHASE_HOLD:
        if ((now - s_demo_hold_t0) >= MENU_DEMO_STAGE_MS)
        {
            if (g_menu_demo.stage < APP_MENU_DEMO_STAGES)
                demo_start_stage(g_menu_demo.stage);
            else
                demo_restore_start();
        }
        break;

    case DEMO_PHASE_RESTORE:
        if (g_adc_strategy_mode == g_menu_demo.saved_mode &&
            g_adc_strategy_req == (uint8_t)ADC_MODE_NONE &&
            (now - s_demo_restore_t0) >= MENU_DEMO_RESTORE_MS)
        {
            uint8_t res;

            if (g_adc_strategy_last_result == 0U)
                res = APP_MENU_DEMO_RES_FAIL;
            else if (g_menu_demo.cancelled != 0U)
                res = APP_MENU_DEMO_RES_CANCEL;
            else if (g_menu_demo.fail_mask != 0U ||
                     g_menu_demo.done_mask != APP_MENU_DEMO_DONE_ALL)
                res = APP_MENU_DEMO_RES_FAIL;
            else
                res = APP_MENU_DEMO_RES_PASS;
            demo_finish(res);
        }
        else if ((now - s_demo_restore_t0) >= MENU_DEMO_TIMEOUT_MS)
        {
            demo_finish(APP_MENU_DEMO_RES_FAIL);
        }
        break;

    default:
        break;
    }
}

/* ===================== ADC 实时监控项（从策略/应用读取） ===================== */
static int32_t get_adc_raw(void)     { return (int32_t)g_adc_test.latest_raw; }
static int32_t get_adc_raw2(void)    { return (int32_t)g_adc_test.latest_raw2; }
static int32_t get_adc_mv(void)      { return (int32_t)g_adc_test.latest_mv; }
static int32_t get_adc_mv2(void)     { return (int32_t)g_adc_test.latest_mv2; }
static int32_t get_adc_total(void)   { return (int32_t)g_adc_test.samples_total; }
static int32_t get_adc_drop(void)    { return (int32_t)g_adc_test.samples_dropped; }
static int32_t get_adc_avail(void)   { return (int32_t)g_adc_test.available; }
static int32_t get_adc_cap(void)     { return (int32_t)g_adc_test.capacity; }
static int32_t get_adc_wrap(void)    { return (int32_t)g_adc_test.dma_wrap; }
static int32_t get_adc_err(void)     { return (int32_t)g_adc_test.dma_err; }
static int32_t get_adc_avg(void)     { return (int32_t)g_adc_test.avg_raw; }
static int32_t get_adc_consumed(void){ return (int32_t)g_adc_test.samples_consumed; }
static int32_t get_selftest_err(void){ return (int32_t)g_adc_test.selftest_errors; }
static int32_t get_echo_bytes(void)  { return (int32_t)g_usart_test.echo_bytes; }
static int32_t get_echo_state(void)  { return (int32_t)g_usart_test.echo_enabled; }
static int32_t get_drain_state(void) { return (int32_t)g_adc_consume_enabled; }

/* ===================== 声明式菜单结构（核心代码） ===================== */
static Menu s_menu_main;
static Menu s_menu_periph;
static Menu s_menu_display;
static Menu s_menu_ring;
static Menu s_menu_about;

static MenuItem s_items_periph[] = {
    MENU_TITLE_ITEM("Peripherals"),
    MENU_TOGGLE_ITEM("LED",       &s_led_on, on_led_change),
    MENU_ACTION_ITEM("Reset ENC", on_reset_enc),
    MENU_VALUE_ITEM("Clicks",     get_clicks, "", on_reset_clicks),
    MENU_VALUE_ITEM("EncRaw",     get_raw,    "", NULL),
    MENU_END_ITEM(),
};

static MenuItem s_items_display[] = {
    MENU_TITLE_ITEM("Display"),
    MENU_INT_ITEM("Bright",  &s_contrast, 15, 255, 16, on_contrast_change),
    MENU_TOGGLE_ITEM("Invert", &s_disp_invert, on_invert_change),
    MENU_TOGGLE_ITEM("Flip",   &s_disp_flip,   on_flip_change),
    MENU_TOGGLE_ITEM("Wrap",   &s_wrap_scroll, on_wrap_change),
    MENU_ENUM_ITEM("Anim",   &s_anim_mode, k_anim_opts, 3, on_anim_change),
    MENU_VALUE_ITEM("I2C Er", get_i2c_err,   "", NULL),
    MENU_ACTION_ITEM("Clr I2C", on_clear_i2c),
    MENU_END_ITEM(),
};

static MenuItem s_items_ring[] = {
    /* 第 0 项作为顶行摘要（单击仍可返回上级）：RING VOFA PASS */
    MENU_DYN_ITEM("",     get_summary_text, NULL),
    /* ---- 顶屏同屏监控：最新值 + 水位 + 演示结果 ---- */
    MENU_DYN_ITEM("ADC",  get_adc_value_text, NULL),           /* R<raw> V<mv> */
    MENU_DYN_ITEM("Sts",  get_stats_text, NULL),               /* U<avail> D<drop> */
    MENU_DYN_ITEM("",     get_demo_items_text0, NULL),         /* P:O I:O R:O D:O */
    MENU_DYN_ITEM("",     get_demo_items_text1, NULL),         /* S:O J:O U:O T:O */
    MENU_DYN_ITEM("Demo", get_demo_text, on_demo_action),      /* 单击启动 / 再击取消 */
    MENU_DYN_ITEM("ADC Mode", get_adc_mode_text, on_adc_mode_cycle), /* 单击循环八策略 */
    /* ---- 操作项 ---- */
    MENU_TOGGLE_ITEM("Drain",    &s_drain_on, on_drain_change),
    MENU_TOGGLE_ITEM("Echo",     &s_echo_on, on_echo_change),
    MENU_TOGGLE_ITEM("Vofa Plot", &s_vofa_on, on_vofa_change),
    MENU_ACTION_ITEM("Flush", on_flush_rx),
    MENU_ACTION_ITEM("SelfTest", on_selftest),
    MENU_ACTION_ITEM("Clr Stats", on_clear_stats),
    /* ---- ADC 策略状态（详细诊断） ---- */
    MENU_VALUE_ITEM("Raw",   get_adc_raw,  "", NULL),
    MENU_VALUE_ITEM("mV",    get_adc_mv,   "", NULL),
    MENU_VALUE_ITEM("Raw2",  get_adc_raw2, "", NULL),
    MENU_VALUE_ITEM("mV2",   get_adc_mv2,  "", NULL),
    MENU_VALUE_ITEM("Total", get_adc_total, "", NULL),
    MENU_VALUE_ITEM("Drop",  get_adc_drop,  "", NULL),
    MENU_VALUE_ITEM("Avail", get_adc_avail, "", NULL),
    MENU_VALUE_ITEM("Cap",   get_adc_cap,   "", NULL),
    MENU_VALUE_ITEM("Wrap",  get_adc_wrap,  "", NULL),
    MENU_VALUE_ITEM("DMA Err", get_adc_err, "", NULL),
    MENU_VALUE_ITEM("Avg",   get_adc_avg,   "", NULL),
    MENU_VALUE_ITEM("Read",  get_adc_consumed, "", NULL),
    MENU_VALUE_ITEM("TestErr", get_selftest_err, "", NULL),
    MENU_VALUE_ITEM("Echoed", get_echo_bytes, "", NULL),
    MENU_VALUE_ITEM("EchoOn", get_echo_state, "", NULL),
    MENU_VALUE_ITEM("DrainOn", get_drain_state, "", NULL),
    /* ---- 系统信息 ---- */
    MENU_VALUE_ITEM("UpTime", get_uptime, "s", NULL),
    MENU_VALUE_ITEM("Steps",  get_steps,  "",  NULL),
    MENU_END_ITEM(),
};

static MenuItem s_items_about[] = {
    MENU_TITLE_ITEM("About"),
    MENU_TEXT_ITEM("MCU",   "F103C8"),
    MENU_TEXT_ITEM("ADC",   "PA0/PA1"),
    MENU_TEXT_ITEM("Clock", "12MHz"),
    MENU_TEXT_ITEM("OLED",  "128x64"),
    MENU_END_ITEM(),
};

static MenuItem s_items_main[] = {
    MENU_TITLE_ITEM("Main Menu"),
    MENU_SUBMENU_ITEM("ADC Monitor", &s_menu_ring),
    MENU_SUBMENU_ITEM("Peripherals", &s_menu_periph),
    MENU_SUBMENU_ITEM("Display",     &s_menu_display),
    MENU_SUBMENU_ITEM("About",       &s_menu_about),
    MENU_END_ITEM(),
};

/* ===================== EC11 按键（MultiButton） ===================== */
static Button ec11_btn;
static volatile uint8_t s_single_click = 0;
static volatile uint8_t s_long_press   = 0;

static uint8_t ec11_btn_level(uint8_t btn_id)
{
    (void)btn_id;
    return EC11_Read_KeyLevel();
}

static void ec11_btn_callback(Button *btn)
{
    ButtonEvent ev = button_get_event(btn);
    if (ev == BTN_SINGLE_CLICK)
    {
        s_single_click = 1;
        s_click_cnt++;
    }
    else if (ev == BTN_LONG_PRESS_START)
    {
        s_long_press = 1;
    }
}

/* ===================== ADC 页动态刷新（脏标志 + 节流） ===================== */
#define APP_MONITOR_MIN_REFRESH_MS (100U)

typedef struct
{
    uint32_t sec;
    uint32_t strategy_mode;
    uint32_t raw;
    uint32_t raw2;
    uint32_t mv;
    uint32_t mv2;
    uint32_t total;
    uint32_t dropped;
    uint32_t avail;
    uint32_t cap;
    uint32_t wrap;
    uint32_t dma_err;
    uint32_t consumed;
    uint32_t avg;
    uint32_t poll_calls;
    uint32_t echo_bytes;
    uint8_t  echo_state;
    uint8_t  vofa_state;
    uint8_t  drain_state;
    int32_t  test;
    int32_t  test_err;
    int32_t  step;
    uint8_t  demo_active;
    uint8_t  demo_result;
    uint8_t  demo_stage;
    uint8_t  demo_done;
    uint8_t  demo_fail;
    uint8_t  demo_cancelled;
} adc_monitor_snapshot_t;

static adc_monitor_snapshot_t s_adc_mon_snap;
static uint8_t  s_adc_mon_snap_valid  = 0U;
static uint32_t s_adc_mon_last_refresh = 0U;

/** @brief 采样 ADC 页所有动态显示项 */
static void adc_monitor_snapshot(adc_monitor_snapshot_t *snap, uint32_t now)
{
    memset(snap, 0, sizeof(*snap));
    snap->sec        = now / 1000U;
    snap->strategy_mode = (uint32_t)adc_mode_current();
    snap->raw        = g_adc_test.latest_raw;
    snap->raw2       = g_adc_test.latest_raw2;
    snap->mv         = g_adc_test.latest_mv;
    snap->mv2        = g_adc_test.latest_mv2;
    snap->total      = g_adc_test.samples_total;
    snap->dropped    = g_adc_test.samples_dropped;
    snap->avail      = g_adc_test.available;
    snap->cap        = g_adc_test.capacity;
    snap->wrap       = g_adc_test.dma_wrap;
    snap->dma_err    = g_adc_test.dma_err;
    snap->consumed   = g_adc_test.samples_consumed;
    snap->avg        = g_adc_test.avg_raw;
    snap->poll_calls = g_adc_test.poll_calls;
    snap->echo_bytes = g_usart_test.echo_bytes;
    snap->echo_state = g_usart_test.echo_enabled;
    snap->vofa_state = VofaPlot_IsEnabled();
    snap->drain_state = g_adc_consume_enabled;
    snap->test       = (g_adc_test.selftest_done != 0U)
                         ? (g_adc_test.selftest_pass ? 1 : 0) : -1;
    snap->test_err   = (int32_t)g_adc_test.selftest_errors;
    snap->step       = EC11_GetSteps();
    snap->demo_active    = g_menu_demo.active;
    snap->demo_result    = g_menu_demo.result;
    snap->demo_stage     = g_menu_demo.stage;
    snap->demo_done      = g_menu_demo.done_mask;
    snap->demo_fail      = g_menu_demo.fail_mask;
    snap->demo_cancelled = g_menu_demo.cancelled;
}

/* ===================== 应用初始化与主任务 ===================== */
void AppMenuTest_Init(void)
{
    EC11_Init();

    button_init(&ec11_btn, ec11_btn_level, 0, 0);
    button_attach(&ec11_btn, BTN_SINGLE_CLICK,     ec11_btn_callback);
    button_attach(&ec11_btn, BTN_LONG_PRESS_START, ec11_btn_callback);
    button_start(&ec11_btn);

    /* 1. 绑定显示设备（换屏仅需替换此处） */
    menu_hal_init_oled(&g_oled);
    menu_hal_clear();
    menu_hal_flush();

    /* 2. 初始化声明式菜单树并进入主菜单 */
    menu_init_widgets(&s_menu_periph,  s_items_periph);
    menu_init_widgets(&s_menu_display, s_items_display);
    menu_init_widgets(&s_menu_ring,    s_items_ring);
    menu_init_widgets(&s_menu_about,   s_items_about);
    menu_init_widgets(&s_menu_main,    s_items_main);
    menu_set_focus(&s_menu_main);

    /* 3. 立即渲染一次主菜单：避免上电抖动事件把焦点退到 NULL（Desktop 页） */
    menu_mark_dirty();
    menu_render();

    /* 4. 清掉上电瞬间 EC11 / 按键的抖动缓存，防止首次进主循环时被误判为操作 */
    EC11_Reset();
    s_single_click = 0;
    s_long_press   = 0;

    /* 5. 同步回显 / VOFA / ADC 策略开关显示状态 */
    s_echo_on = (g_usart_test.echo_enabled != 0U);
    s_vofa_on = (VofaPlot_IsEnabled() != 0U);
    s_drain_on = (g_adc_consume_enabled != 0U);
    s_adc_mode_refresh_pending = 0U;

    /* 6. Run Demo Test 初始状态（BSS 清零后仍显式置 IDLE，避免暖复位残留） */
    memset((void *)&g_menu_demo, 0, sizeof(g_menu_demo));
    g_menu_demo.result = APP_MENU_DEMO_RES_IDLE;
    s_demo_phase = (uint8_t)DEMO_PHASE_IDLE;
}

void AppMenuTest_Task(void)
{
    static uint32_t s_btn_tick  = 0;
    static bool     s_desk_init = false;
    bool force_render = false;

    /* Run Demo Test 非阻塞状态机：与菜单/刷新/串口任务并行推进 */
    menu_demo_task(GetTick_ms());

    if (GetTick_ms() - s_btn_tick >= 5U)
    {
        button_ticks();
        s_btn_tick = GetTick_ms();
    }

    Menu *m = menu_get_focus();
    if (m != NULL)
    {
        s_desk_init = false;

        /* 1. 编码器事件注入（编辑态由 free_menu 内部自动接管调值）
         *    EC11_GetDiff() 可能一次返回多步（快速旋转时），必须按步数循环注入，
         *    否则会出现"转一格菜单跳两格"或"漏步"的跳跃感。 */
        int32_t diff = EC11_GetDiff();
        while (diff > 0)
        {
            menu_event_inject_focus(MENU_EVENT_WHEEL_UP);
            diff--;
        }
        while (diff < 0)
        {
            menu_event_inject_focus(MENU_EVENT_WHEEL_DOWN);
            diff++;
        }

        /* 2. 按键事件注入 */
        if (s_single_click)
        {
            s_single_click = 0;
            menu_event_inject_focus(MENU_EVENT_ENTER);
        }
        if (s_long_press)
        {
            s_long_press = 0;
            menu_event_inject_focus(MENU_EVENT_BACK);
        }

        /* 2.1 ADC Mode 请求已由 adc_strategy_task() 处理完毕且新策略生效：
         *     立刻强制刷新一次 OLED，绕过快照节流与 Echo 数据流让路。 */
        if (s_adc_mode_refresh_pending != 0U &&
            g_adc_strategy_req == (uint8_t)ADC_MODE_NONE)
        {
            s_adc_mode_refresh_pending = 0U;
            s_adc_mon_snap_valid = 0U;
            menu_mark_dirty();
            force_render = true;
        }

        /* 3. ADC 页动态监控数据按需标脏：先比对快照，再按节流周期重绘 */
        if (menu_get_focus() == &s_menu_ring)
        {
            const uint32_t now = GetTick_ms();
            adc_monitor_snapshot_t cur;

            /* 串口指令可能改 Echo/Vofa/Drain，同步菜单开关显示 */
            if (s_echo_on != (g_usart_test.echo_enabled != 0U)) {
                s_echo_on = (g_usart_test.echo_enabled != 0U);
                menu_mark_dirty();
            }
            if (s_vofa_on != (VofaPlot_IsEnabled() != 0U)) {
                s_vofa_on = (VofaPlot_IsEnabled() != 0U);
                menu_mark_dirty();
            }
            if (s_drain_on != (g_adc_consume_enabled != 0U)) {
                s_drain_on = (g_adc_consume_enabled != 0U);
                menu_mark_dirty();
            }

            adc_monitor_snapshot(&cur, now);

            if (s_adc_mon_snap_valid == 0U ||
                memcmp(&cur, &s_adc_mon_snap, sizeof(cur)) != 0)
            {
                if (s_adc_mon_snap_valid == 0U ||
                    (now - s_adc_mon_last_refresh) >= APP_MONITOR_MIN_REFRESH_MS)
                {
                    s_adc_mon_snap = cur;
                    s_adc_mon_snap_valid = 1U;
                    s_adc_mon_last_refresh = now;
                    /* Echo 数据流期间不因监控数值变化触发 OLED 刷新：软件 I2C
                     * 会阻塞主循环，可能让 ADC 软环溢出；输入事件仍可正常刷新，
                     * 关闭 Echo 后监控页自动补刷。 */
                    if (g_usart_test.echo_enabled == 0U)
                    {
                        menu_mark_dirty();
                    }
                }
            }
        }
        else
        {
            s_adc_mon_snap_valid = 0U;   /* 重新进入 ADC 页时立即刷新一次 */
        }

        /* 4. 一站式按需渲染（配合底层脏页差分刷新，零延迟高帧率）
         *    Echo 数据流期间优先保证 UART RX/TX 消费：软件 I2C 刷新会阻塞主循环，
         *    待收发排空后再补刷。 */
        if (menu_is_dirty())
        {
            if (!force_render &&
                g_usart_test.echo_enabled != 0U &&
                (MyUart_Available() != 0U || MyUart_TxUsed() != 0U))
            {
                /* 保持 dirty，空闲后下一轮补刷 */
            }
            else
            {
                menu_render();
            }
        }
    }
    else
    {
        /* 退出顶层菜单后的简洁桌面页 */
        if (!s_desk_init)
        {
            const MenuDisplay *disp = menu_hal_get_display();
            uint8_t fh = (disp != NULL) ? disp->cfg.font_height : 16U;
            menu_hal_clear();
            menu_hal_draw_string(0, 0,  "== Desktop ==");
            menu_hal_draw_string(0, fh, "Click -> Menu");
            menu_hal_flush();
            s_desk_init = true;
        }
        if (s_single_click || s_long_press)
        {
            s_single_click = 0;
            s_long_press   = 0;
            menu_set_focus(&s_menu_main);
        }
    }
}
