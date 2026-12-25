/**
 * @file    app_adc_test.c
 * @brief   ADC 策略实验室应用实现
 * @details 主循环里调用 adc_strategy_poll_run() 与 adc_strategy_read() 消费样本，
 *          并维护 g_adc_test 供 OLED / 串口 / SWD 观测。
 *          自检通过 11 ms 窗口内的样本增长判断采集链路是否工作，
 *          对 POLL/TIM/中断/DMA 各策略都适用。
 */

#include "app_adc_test.h"
#include "adc_strategy.h"
#include "My_Adc.h"
#include "delay.h"
#include "My_Usart.h"

#include <string.h>

#define APP_ADC_DRAIN_CHUNK   64U
#define APP_ADC_SELFTEST_MS   25U

AppAdcTest_Status_t g_adc_test;
volatile uint8_t g_adc_consume_enabled = 1U;

static uint16_t s_drain_buf[APP_ADC_DRAIN_CHUNK];

static uint8_t selftest_finish(uint16_t errors)
{
    g_adc_test.selftest_done   = 1U;
    g_adc_test.selftest_pass   = (errors == 0U) ? 1U : 0U;
    g_adc_test.selftest_errors = errors;
    g_adc_test.selftest_runs++;
    if (errors == 0U) {
        g_adc_test.selftest_passes++;
    } else {
        g_adc_test.selftest_fails++;
    }
    return (errors == 0U) ? 1U : 0U;
}

uint8_t App_ADC_Test_RunSelfTest(void)
{
    adc_strategy_stats_t st0 = {0};
    adc_strategy_stats_t st1 = {0};
    uint16_t errors = 0U;

    if (adc_strategy_current() == NULL) {
        return selftest_finish(1U);
    }

    adc_strategy_get_stats(&st0);
    adc_strategy_poll_run();
    Delay_ms(APP_ADC_SELFTEST_MS);
    adc_strategy_poll_run();
    adc_strategy_get_stats(&st1);

    if (st1.samples_total <= st0.samples_total) {
        errors++;                 /* 采集链路没有产生新样本 */
    }
    if (st1.latest_raw > MY_ADC_FULL_SCALE) {
        errors++;
    }
    if (st1.latest_mv > MY_ADC_VREF_MV) {
        errors++;
    }
    if (st1.capacity == 0U) {
        errors++;
    }
    if (st1.init_ok == 0U) {
        errors++;
    }
    if (st1.samples_dropped > st1.samples_total) {
        errors++;
    }

    return selftest_finish(errors);
}

void App_ADC_Test_Init(void)
{
    static const uint8_t banner[] = "boot: 0,0,0,0\n";

    memset(&g_adc_test, 0, sizeof(g_adc_test));
    g_adc_consume_enabled = 1U;

    (void)adc_strategy_switch(ADC_MODE_RING);
    (void)App_ADC_Test_RunSelfTest();

    (void)MyUart_Write(banner, (uint16_t)(sizeof(banner) - 1U));
}

void App_ADC_Test_Task(void)
{
    adc_strategy_stats_t st = {0};
    uint16_t n;

    adc_strategy_poll_run();
    g_adc_test.poll_calls++;

    if (g_adc_consume_enabled != 0U) {
        n = adc_strategy_read(s_drain_buf, APP_ADC_DRAIN_CHUNK);
        if (n > 0U) {
            uint32_t sum = 0U;

            for (uint16_t i = 0U; i < n; i++) {
                sum += s_drain_buf[i];
            }
            g_adc_test.samples_consumed += n;
            g_adc_test.avg_raw = (uint16_t)(sum / n);
            g_adc_test.latest_raw = s_drain_buf[n - 1U];
            g_adc_test.latest_mv = MyAdc_RawToMillivolt(g_adc_test.latest_raw);
        }
    }

    adc_strategy_get_stats(&st);
    g_adc_test.samples_total   = st.samples_total;
    g_adc_test.samples_dropped = st.samples_dropped;
    g_adc_test.dma_wrap        = st.dma_wrap;
    g_adc_test.dma_err         = st.dma_err;
    g_adc_test.latest_raw      = st.latest_raw;
    g_adc_test.latest_raw2     = st.latest_raw2;
    g_adc_test.latest_mv       = st.latest_mv;
    g_adc_test.latest_mv2      = st.latest_mv2;
    g_adc_test.available       = st.available;
    g_adc_test.capacity        = st.capacity;
}

void App_ADC_Test_SetConsume(uint8_t enable)
{
    g_adc_consume_enabled = (enable != 0U) ? 1U : 0U;
}

void App_ADC_Test_ClearStats(void)
{
    adc_strategy_clear_stats();

    g_adc_test.samples_consumed = 0U;
    g_adc_test.samples_total    = 0U;
    g_adc_test.samples_dropped  = 0U;
    g_adc_test.dma_wrap         = 0U;
    g_adc_test.dma_err          = 0U;
    g_adc_test.avg_raw          = 0U;
}

void App_ADC_Test_Flush(void)
{
    adc_strategy_flush();
}
