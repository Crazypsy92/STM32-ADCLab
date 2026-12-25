/**
 * @file    adc_strategy_int.c
 * @brief   INT 策略：EOC 中断逐样本入软环（适配 ADC_Interrupt_Single_Channel）
 * @details 参考工程 ADC_Interrupt_Single_Channel：
 *          ADC 连续转换 + EOCIE 中断，ISR 读 DR 并写入 256 样本软环。
 *          与参考工程相比：软环复用 ring_buffer（SPSC、2 的幂容量），
 *          不再使用 write_index/read_index/count 三变量与取模。
 */

#include "adc_strategy.h"
#include "My_Adc.h"

static uint8_t int_init(void)
{
    adc_strategy_int_pool_t *p = adc_strategy_pool_int();

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(1U, 1U, 0U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY, MY_ADC_SAMPLE_TIME);
    (void)ring_buffer_init(&p->ring, p->ring_storage, ADC_INT_RING_SAMPLES * 2U);

    MyAdc_Start();
    MyAdc_EnableEOSIT(1U);
    MyAdc_StartRegular();
    return 1U;
}

static void int_deinit(void)
{
    MyAdc_EnableEOSIT(0U);
}

static void int_on_eoc(void)
{
    adc_strategy_int_pool_t *p = adc_strategy_pool_int();
    uint16_t raw = MyAdc_ReadRegular();   /* 读 DR 同时清 EOC */

    p->latest_raw = raw;
    p->samples_total++;

    if (ring_buffer_free(&p->ring) >= 2U) {
        (void)ring_buffer_put(&p->ring, (uint8_t)(raw & 0xFFU));
        (void)ring_buffer_put(&p->ring, (uint8_t)(raw >> 8));
    } else {
        p->samples_dropped++;
    }
}

static uint16_t int_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_int_pool_t *p = adc_strategy_pool_int();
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

static void int_flush(void)
{
    adc_strategy_int_pool_t *p = adc_strategy_pool_int();

    ring_buffer_reset(&p->ring);
}

static void int_clear_stats(void)
{
    adc_strategy_int_pool_t *p = adc_strategy_pool_int();

    p->samples_total = 0U;
    p->samples_dropped = 0U;
}

static void int_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_int_pool_t *p = adc_strategy_pool_int();

    adc_strategy_fill_ring_stats(out, p->samples_total, p->samples_dropped,
                                 (uint16_t)(ring_buffer_used(&p->ring) / 2U),
                                 ADC_INT_RING_SAMPLES,
                                 p->latest_raw, p->latest_raw2, 0U, 0U);
}

const adc_buf_strategy_t adc_strategy_int = {
    .name        = "int",
    .mode        = ADC_MODE_INT,
    .capacity    = ADC_INT_RING_SAMPLES,
    .ram_bytes   = (uint16_t)sizeof(adc_strategy_int_pool_t),
    .init        = int_init,
    .deinit      = int_deinit,
    .on_dma_ht   = NULL,
    .on_dma_tc   = NULL,
    .on_adc_eoc  = int_on_eoc,
    .on_tim      = NULL,
    .on_dma_err  = NULL,
    .poll        = NULL,
    .read        = int_read,
    .flush       = int_flush,
    .clear_stats = int_clear_stats,
    .get_stats   = int_get_stats,
};
