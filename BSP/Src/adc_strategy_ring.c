/**
 * @file    adc_strategy_ring.c
 * @brief   RING 策略：循环 DMA + HT/TC 中断 + 软件环（适配 Adc_Ring_Buffer）
 * @details 参考工程 Adc_Ring_Buffer：DMA 循环模式把 ADC 数据搬入缓存，
 *          DMA 中断里写入 256 样本软环，主循环批量消费。
 *          本实现：DMA 缓存 32 个采样（HT/TC 各 16），软环 256 个采样；
 *          ISR 用 ring_buffer_write 批量入环，满则统计丢弃。
 */

#include "adc_strategy.h"
#include "My_Adc.h"

#define ADC_RING_HALF   (ADC_RING_DMA_SAMPLES / 2U)

static uint8_t ring_init(void)
{
    adc_strategy_ring_pool_t *p = adc_strategy_pool_ring();

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(1U, 1U, 1U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY, MY_ADC_SAMPLE_TIME);
    (void)ring_buffer_init(&p->ring, p->ring_storage, ADC_RING_SAMPLES * 2U);

    MyAdc_Start();
    MyAdc_DmaConfig(p->dma, ADC_RING_DMA_SAMPLES, 1U, 1U);
    MyAdc_StartRegular();
    return 1U;
}

static void ring_push(adc_strategy_ring_pool_t *p, const uint16_t *src, uint16_t count)
{
    uint16_t bytes = (uint16_t)(count * 2U);
    uint16_t written = ring_buffer_write(&p->ring, (const uint8_t *)src, bytes);
    uint16_t stored = (uint16_t)(written / 2U);

    p->samples_total += count;
    p->samples_dropped += (uint32_t)(count - stored);
    if (count > 0U) {
        p->latest_raw = src[count - 1U];
    }
}

static void ring_on_ht(void)
{
    adc_strategy_ring_pool_t *p = adc_strategy_pool_ring();

    ring_push(p, &p->dma[0], ADC_RING_HALF);
}

static void ring_on_tc(void)
{
    adc_strategy_ring_pool_t *p = adc_strategy_pool_ring();

    ring_push(p, &p->dma[ADC_RING_HALF], ADC_RING_HALF);
    p->dma_wrap++;
}

static void ring_on_err(void)
{
    adc_strategy_pool_ring()->dma_err++;
}

static uint16_t ring_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_ring_pool_t *p = adc_strategy_pool_ring();
    uint16_t n = 0U;

    while (n < len && ring_buffer_used(&p->ring) >= 2U) {
        uint8_t lo = 0U;
        uint8_t hi = 0U;

        if (!ring_buffer_get(&p->ring, &lo) || !ring_buffer_get(&p->ring, &hi)) {
            break;
        }
        dst[n++] = (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
    }
    return n;
}

static void ring_flush(void)
{
    ring_buffer_reset(&adc_strategy_pool_ring()->ring);
}

static void ring_clear_stats(void)
{
    adc_strategy_ring_pool_t *p = adc_strategy_pool_ring();

    p->samples_total = 0U;
    p->samples_dropped = 0U;
    p->dma_wrap = 0U;
    p->dma_err = 0U;
}

static void ring_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_ring_pool_t *p = adc_strategy_pool_ring();

    adc_strategy_fill_ring_stats(out, p->samples_total, p->samples_dropped,
                                 (uint16_t)(ring_buffer_used(&p->ring) / 2U),
                                 ADC_RING_SAMPLES,
                                 p->latest_raw, p->latest_raw2,
                                 p->dma_wrap, p->dma_err);
}

const adc_buf_strategy_t adc_strategy_ring = {
    .name        = "ring",
    .mode        = ADC_MODE_RING,
    .capacity    = ADC_RING_SAMPLES,
    .ram_bytes   = (uint16_t)sizeof(adc_strategy_ring_pool_t),
    .init        = ring_init,
    .deinit      = NULL,
    .on_dma_ht   = ring_on_ht,
    .on_dma_tc   = ring_on_tc,
    .on_adc_eoc  = NULL,
    .on_tim      = NULL,
    .on_dma_err  = ring_on_err,
    .poll        = NULL,
    .read        = ring_read,
    .flush       = ring_flush,
    .clear_stats = ring_clear_stats,
    .get_stats   = ring_get_stats,
};
