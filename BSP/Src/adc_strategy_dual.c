/**
 * @file    adc_strategy_dual.c
 * @brief   DUAL 策略：规则组 2 通道扫描 + 成对软环（适配 Adc_Dual_Channel）
 * @details 参考工程 Adc_Dual_Channel：ADC 规则组 2 rank 扫描（PA0/PA1），
 *          DMA 循环搬运两个通道的数据，主循环批量消费。
 *          本实现：DMA 缓存 32 对（64 半字，HT/TC 各 16 对），
 *          成对软环 128 对（每对 4 字节：PA0 低高、PA1 低高）。
 *          read() 返回 PA0 样本，同时把对应 PA1 更新到 latest_raw2。
 */

#include "adc_strategy.h"
#include "My_Adc.h"

#define ADC_DUAL_HALF_PAIRS   (ADC_DUAL_DMA_PAIRS / 2U)

static uint8_t dual_init(void)
{
    adc_strategy_dual_pool_t *p = adc_strategy_pool_dual();

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(2U, 1U, 1U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY, MY_ADC_SAMPLE_TIME);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_2, MY_ADC_CH_SECONDARY, MY_ADC_SAMPLE_TIME);
    (void)ring_buffer_init(&p->ring, p->ring_storage, ADC_DUAL_RING_PAIRS * 4U);

    MyAdc_Start();
    MyAdc_DmaConfig(p->dma, (uint16_t)(2U * ADC_DUAL_DMA_PAIRS), 1U, 1U);
    MyAdc_StartRegular();
    return 1U;
}

static void dual_push_pairs(adc_strategy_dual_pool_t *p,
                            const uint16_t *src, uint16_t pairs)
{
    uint16_t bytes = (uint16_t)(pairs * 4U);
    uint16_t written = ring_buffer_write(&p->ring, (const uint8_t *)src, bytes);
    uint16_t stored = (uint16_t)(written / 4U);

    p->samples_total += pairs;
    p->samples_dropped += (uint32_t)(pairs - stored);
    if (pairs > 0U) {
        p->latest_raw = src[2U * (pairs - 1U)];
        p->latest_raw2 = src[2U * (pairs - 1U) + 1U];
    }
}

static void dual_on_ht(void)
{
    adc_strategy_dual_pool_t *p = adc_strategy_pool_dual();

    dual_push_pairs(p, &p->dma[0], ADC_DUAL_HALF_PAIRS);
}

static void dual_on_tc(void)
{
    adc_strategy_dual_pool_t *p = adc_strategy_pool_dual();

    dual_push_pairs(p, &p->dma[2U * ADC_DUAL_HALF_PAIRS], ADC_DUAL_HALF_PAIRS);
    p->dma_wrap++;
}

static void dual_on_err(void)
{
    adc_strategy_pool_dual()->dma_err++;
}

static uint16_t dual_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_dual_pool_t *p = adc_strategy_pool_dual();
    uint16_t n = 0U;

    while (n < len && ring_buffer_used(&p->ring) >= 4U) {
        uint8_t b[4];

        if (ring_buffer_read(&p->ring, b, 4U) != 4U) {
            break;
        }
        dst[n++] = (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
        p->latest_raw2 = (uint16_t)((uint16_t)b[2] | ((uint16_t)b[3] << 8));
    }
    return n;
}

static void dual_flush(void)
{
    ring_buffer_reset(&adc_strategy_pool_dual()->ring);
}

static void dual_clear_stats(void)
{
    adc_strategy_dual_pool_t *p = adc_strategy_pool_dual();

    p->samples_total = 0U;
    p->samples_dropped = 0U;
    p->dma_wrap = 0U;
    p->dma_err = 0U;
}

static void dual_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_dual_pool_t *p = adc_strategy_pool_dual();

    adc_strategy_fill_ring_stats(out, p->samples_total, p->samples_dropped,
                                 (uint16_t)(ring_buffer_used(&p->ring) / 4U),
                                 ADC_DUAL_RING_PAIRS,
                                 p->latest_raw, p->latest_raw2,
                                 p->dma_wrap, p->dma_err);
}

const adc_buf_strategy_t adc_strategy_dual = {
    .name        = "dual",
    .mode        = ADC_MODE_DUAL,
    .capacity    = ADC_DUAL_RING_PAIRS,
    .ram_bytes   = (uint16_t)sizeof(adc_strategy_dual_pool_t),
    .init        = dual_init,
    .deinit      = NULL,
    .on_dma_ht   = dual_on_ht,
    .on_dma_tc   = dual_on_tc,
    .on_adc_eoc  = NULL,
    .on_tim      = NULL,
    .on_dma_err  = dual_on_err,
    .poll        = NULL,
    .read        = dual_read,
    .flush       = dual_flush,
    .clear_stats = dual_clear_stats,
    .get_stats   = dual_get_stats,
};
