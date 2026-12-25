/**
 * @file    adc_strategy_injected.c
 * @brief   INJ 策略：规则组 DMA + 注入组自动触发（适配"打印最新的带注入组"）
 * @details 参考工程 DMA_Single_Cache_Area-打印最新的带注入组：
 *          规则组 PA0 连续转换 + DMA 循环单缓存；注入组 PA1 由规则组
 *          自动触发（JAUTO=1），转换结果在 JDR1，主循环按需读取最新值。
 *          本实现：规则组 128 采样单缓存（最新值语义），注入组最新值放
 *          latest_raw2；主循环 poll() 检查 JEOS 标志并读 JDR1。
 */

#include "adc_strategy.h"
#include "My_Adc.h"

#define ADC_INJ_HALF   (ADC_INJ_SAMPLES / 2U)

static uint8_t inj_init(void)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(1U, 1U, 1U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY, MY_ADC_SAMPLE_TIME);
    MyAdc_ConfigInjected(1U, LL_ADC_INJ_TRIG_SOFTWARE,
                         LL_ADC_INJ_TRIG_FROM_GRP_REGULAR);
    MyAdc_ConfigInjectedRank(LL_ADC_INJ_RANK_1, MY_ADC_CH_SECONDARY,
                             MY_ADC_SAMPLE_TIME);

    MyAdc_Start();
    MyAdc_DmaConfig(p->dma, ADC_INJ_SAMPLES, 1U, 1U);
    MyAdc_StartRegular();
    return 1U;
}

static void inj_on_ht(void)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    p->samples_total += ADC_INJ_HALF;
    p->latest_raw = p->dma[ADC_INJ_HALF - 1U];
    p->new_sample = 1U;
}

static void inj_on_tc(void)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    p->samples_total += ADC_INJ_HALF;
    p->latest_raw = p->dma[ADC_INJ_SAMPLES - 1U];
    p->new_sample = 1U;
    p->dma_wrap++;
}

static void inj_on_err(void)
{
    adc_strategy_pool_injected()->dma_err++;
}

static void inj_poll(void)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    if (LL_ADC_IsActiveFlag_JEOS(MY_ADC_INSTANCE) != 0U) {
        p->latest_raw2 = MyAdc_ReadInjected();
        LL_ADC_ClearFlag_JEOS(MY_ADC_INSTANCE);
    }
}

static uint16_t inj_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    if (dst == NULL || len == 0U || p->new_sample == 0U) {
        return 0U;
    }
    dst[0] = p->latest_raw;
    p->new_sample = 0U;
    p->samples_consumed++;
    return 1U;
}

static void inj_flush(void)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    p->new_sample = 0U;
    p->samples_consumed = p->samples_total;
}

static void inj_clear_stats(void)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    p->samples_total = 0U;
    p->samples_consumed = 0U;
    p->dma_wrap = 0U;
    p->dma_err = 0U;
}

static void inj_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_injected_pool_t *p = adc_strategy_pool_injected();

    adc_strategy_fill_latest_stats(out, p->samples_total, p->samples_consumed,
                                   p->new_sample, p->latest_raw, p->latest_raw2,
                                   p->dma_wrap, p->dma_err,
                                   ADC_INJ_SAMPLES);
}

const adc_buf_strategy_t adc_strategy_injected = {
    .name        = "inj",
    .mode        = ADC_MODE_INJECTED,
    .capacity    = ADC_INJ_SAMPLES,
    .ram_bytes   = (uint16_t)sizeof(adc_strategy_injected_pool_t),
    .init        = inj_init,
    .deinit      = NULL,
    .on_dma_ht   = inj_on_ht,
    .on_dma_tc   = inj_on_tc,
    .on_adc_eoc  = NULL,
    .on_tim      = NULL,
    .on_dma_err  = inj_on_err,
    .poll        = inj_poll,
    .read        = inj_read,
    .flush       = inj_flush,
    .clear_stats = inj_clear_stats,
    .get_stats   = inj_get_stats,
};
