/**
 * @file    adc_strategy_poll.c
 * @brief   POLL 策略：软件触发单次转换 + 主循环轮询 EOS（适配 common/My_Adc.c）
 * @details 参考工程 common/common/MyApplication/My_Adc.c 的 ADC_GetVolValue()：
 *          每次在主循环里设置通道、SWSTART、等待 EOS、读 DR。
 *          本实现按 10 ms 周期采样一次，避免主循环每次迭代都阻塞 21 us。
 *          无 DMA、无 ADC 中断；最新值通过 read() 返回 1 个样本。
 */

#include "adc_strategy.h"
#include "My_Adc.h"
#include "delay.h"

#define ADC_POLL_PERIOD_MS   10U
#define ADC_POLL_SPIN_MAX    100000U

static uint8_t poll_init(void)
{
    adc_strategy_poll_pool_t *p = adc_strategy_pool_poll();

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(1U, 0U, 0U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY, MY_ADC_SAMPLE_TIME);
    MyAdc_EnableEOSIT(0U);
    MyAdc_Start();

    p->last_ms = GetTick_ms() - ADC_POLL_PERIOD_MS;   /* 首次 poll 立即采样 */
    return 1U;
}

static void poll_deinit(void)
{
    MyAdc_EnableEOSIT(0U);
}

static void poll_poll(void)
{
    adc_strategy_poll_pool_t *p = adc_strategy_pool_poll();
    uint32_t now = GetTick_ms();
    uint32_t spin = ADC_POLL_SPIN_MAX;

    if ((now - p->last_ms) < ADC_POLL_PERIOD_MS) {
        return;
    }
    p->last_ms = now;

    MyAdc_StartRegular();
    while ((LL_ADC_IsActiveFlag_EOS(MY_ADC_INSTANCE) == 0U) && (spin-- != 0U)) {
    }
    if (LL_ADC_IsActiveFlag_EOS(MY_ADC_INSTANCE) != 0U) {
        uint16_t raw = MyAdc_ReadRegular();
        LL_ADC_ClearFlag_EOS(MY_ADC_INSTANCE);
        p->latest_raw = raw;
        p->samples_total++;
        p->new_sample = 1U;
    }
}

static uint16_t poll_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_poll_pool_t *p = adc_strategy_pool_poll();

    if (dst == NULL || len == 0U || p->new_sample == 0U) {
        return 0U;
    }
    dst[0] = p->latest_raw;
    p->new_sample = 0U;
    p->samples_consumed++;
    return 1U;
}

static void poll_flush(void)
{
    adc_strategy_poll_pool_t *p = adc_strategy_pool_poll();

    p->new_sample = 0U;
    p->samples_consumed = p->samples_total;
}

static void poll_clear_stats(void)
{
    adc_strategy_poll_pool_t *p = adc_strategy_pool_poll();

    p->samples_total = 0U;
    p->samples_consumed = 0U;
}

static void poll_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_poll_pool_t *p = adc_strategy_pool_poll();

    adc_strategy_fill_latest_stats(out, p->samples_total, p->samples_consumed,
                                   p->new_sample, p->latest_raw, p->latest_raw2,
                                   0U, 0U, 1U);
}

const adc_buf_strategy_t adc_strategy_poll = {
    .name       = "poll",
    .mode       = ADC_MODE_POLL,
    .capacity   = 1U,
    .ram_bytes  = (uint16_t)sizeof(adc_strategy_poll_pool_t),
    .init       = poll_init,
    .deinit     = poll_deinit,
    .on_dma_ht  = NULL,
    .on_dma_tc  = NULL,
    .on_adc_eoc = NULL,
    .on_tim     = NULL,
    .on_dma_err = NULL,
    .poll       = poll_poll,
    .read       = poll_read,
    .flush      = poll_flush,
    .clear_stats = poll_clear_stats,
    .get_stats  = poll_get_stats,
};
