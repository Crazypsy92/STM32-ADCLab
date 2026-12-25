/**
 * @file    vofa_plot.c
 * @brief   VOFA+ FireWater 文本协议数据输出实现（ADC 策略实验室）
 * @details 每 VOFA_PLOT_PERIOD_MS 通过 USART1 TX 环发送一行：
 *          "raw,mv,total,drop\n"
 *            raw   : PA0 最新 ADC 原始值（0..4095）
 *            mv    : PA0 最新电压（0..3300 mV）
 *            total : 当前策略累计转换样本数
 *            drop  : 当前策略累计丢弃样本数
 *          TX 环空间不足时整行放弃，绝不拆帧阻塞。
 */

#include "vofa_plot.h"
#include "bsp_includes.h"

#define VOFA_PLOT_LINE_MAX 64U

static volatile uint8_t g_vofa_plot_enabled = VOFA_PLOT_DEFAULT_ENABLED;
static char     s_vofa_line[VOFA_PLOT_LINE_MAX];
static uint32_t s_vofa_last_ms;
static uint8_t  s_vofa_inited;

void VofaPlot_Init(void)
{
    s_vofa_last_ms = GetTick_ms();
    s_vofa_inited  = 1U;
}

void VofaPlot_Task(void)
{
    adc_strategy_stats_t st = {0};
    uint32_t now;
    int len;

    if (g_vofa_plot_enabled == 0U) {
        return;
    }

    now = GetTick_ms();
    if (s_vofa_inited != 0U &&
        (now - s_vofa_last_ms) < VOFA_PLOT_PERIOD_MS) {
        return;
    }
    s_vofa_last_ms = now;
    s_vofa_inited  = 1U;

    adc_strategy_get_stats(&st);

    len = snprintf(s_vofa_line, sizeof(s_vofa_line),
                   "%u,%u,%lu,%lu\n",
                   (unsigned)st.latest_raw,
                   (unsigned)st.latest_mv,
                   (unsigned long)st.samples_total,
                   (unsigned long)st.samples_dropped);
    if (len <= 0) {
        return;
    }
    if ((size_t)len >= sizeof(s_vofa_line)) {
        len = (int)(sizeof(s_vofa_line) - 1U);
    }

    if (MyUart_TxSpace() < (uint16_t)len) {
        return;
    }
    (void)MyUart_Send_Async((const uint8_t *)s_vofa_line, (uint16_t)len);
}

void VofaPlot_SetEnabled(uint8_t enable)
{
    g_vofa_plot_enabled = (enable != 0U) ? 1U : 0U;
}

uint8_t VofaPlot_IsEnabled(void)
{
    return g_vofa_plot_enabled;
}
