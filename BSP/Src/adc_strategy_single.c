/**
 * @file    adc_strategy_single.c
 * @brief   SINGLE 策略：循环 DMA 单缓存，只保留最新值（适配 DMA_Single_Cache_Area）
 * @details 参考工程：
 *          - DMA_Single_Cache_Area-只打印最新的：DMA 循环填充单缓存，消费者只读最新值；
 *          - DMA_Single_Cache_Area-一下就爆的测试程序：不消费时旧数据被覆盖。
 *          本实现：DMA 循环 128 个采样，HT/TC 中断各发布半块的最新值；
 *          read() 每次最多返回 1 个未读最新样本，其余被覆盖的样本计入丢弃。
 */

#include "adc_strategy.h"
#include "My_Adc.h"

#define ADC_SINGLE_HALF   (ADC_SINGLE_SAMPLES / 2U)

static uint8_t single_init(void)
{
    adc_strategy_single_pool_t *p = adc_strategy_pool_single();

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(1U, 1U, 1U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY, MY_ADC_SAMPLE_TIME);

    MyAdc_Start();
    MyAdc_DmaConfig(p->dma, ADC_SINGLE_SAMPLES, 1U, 1U);
    MyAdc_StartRegular();
    return 1U;
}

static void single_on_ht(void)
{
    adc_strategy_single_pool_t *p = adc_strategy_pool_single();

    p->samples_total += ADC_SINGLE_HALF;
    p->latest_raw = p->dma[ADC_SINGLE_HALF - 1U];
    p->new_sample = 1U;
}

static void single_on_tc(void)
{
    adc_strategy_single_pool_t *p = adc_strategy_pool_single();

    p->samples_total += ADC_SINGLE_HALF;
    p->latest_raw = p->dma[ADC_SINGLE_SAMPLES - 1U];
    p->new_sample = 1U;
    p->dma_wrap++;
}

static void single_on_err(void)
{
    adc_strategy_pool_single()->dma_err++;
}

static uint16_t single_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_single_pool_t *p = adc_strategy_pool_single();

    if (dst == NULL || len == 0U || p->new_sample == 0U) {
        return 0U;
    }
    dst[0] = p->latest_raw;
    p->new_sample = 0U;
    p->samples_consumed++;
    return 1U;
}

static void single_flush(void)
{
    adc_strategy_single_pool_t *p = adc_strategy_pool_single();

    p->new_sample = 0U;
    p->samples_consumed = p->samples_total;
}

static void single_clear_stats(void)
{
    adc_strategy_single_pool_t *p = adc_strategy_pool_single();

    p->samples_total = 0U;
    p->samples_consumed = 0U;
    p->dma_wrap = 0U;
    p->dma_err = 0U;
}

static void single_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_single_pool_t *p = adc_strategy_pool_single();

    adc_strategy_fill_latest_stats(out, p->samples_total, p->samples_consumed,
                                   p->new_sample, p->latest_raw, p->latest_raw2,
                                   p->dma_wrap, p->dma_err,
                                   ADC_SINGLE_SAMPLES);
}

const adc_buf_strategy_t adc_strategy_single = {
    .name        = "single",
    .mode        = ADC_MODE_SINGLE,
    .capacity    = ADC_SINGLE_SAMPLES,
    .ram_bytes   = (uint16_t)sizeof(adc_strategy_single_pool_t),
    .init        = single_init,
    .deinit      = NULL,
    .on_dma_ht   = single_on_ht,
    .on_dma_tc   = single_on_tc,
    .on_adc_eoc  = NULL,
    .on_tim      = NULL,
    .on_dma_err  = single_on_err,
    .poll        = NULL,
    .read        = single_read,
    .flush       = single_flush,
    .clear_stats = single_clear_stats,
    .get_stats   = single_get_stats,
};
