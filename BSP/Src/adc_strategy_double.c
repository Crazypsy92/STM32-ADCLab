/**
 * @file    adc_strategy_double.c
 * @brief   DOUBLE 策略：Normal DMA 双缓存乒乓（适配 ADC_Double_Cache_Area）
 * @details 参考工程 ADC_Double_Cache_Area：两块缓存 A/B，DMA Normal 模式
 *          填满一块后切到另一块，已填满块交给消费者处理。
 *          本实现：每块 128 个采样；TC 中断里发布就绪块并重新武装 DMA
 *          指向下一块。消费者未及时取走就绪块时，旧数据被覆盖并计入丢弃。
 */

#include "adc_strategy.h"
#include "My_Adc.h"

static uint8_t double_init(void)
{
    adc_strategy_double_pool_t *p = adc_strategy_pool_double();

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(1U, 1U, 1U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY, MY_ADC_SAMPLE_TIME);

    p->active = 0U;
    p->ready_idx = 0U;
    p->ready_valid = 0U;

    MyAdc_Start();
    MyAdc_DmaConfig(p->buf[p->active], ADC_DOUBLE_SAMPLES, 0U, 0U);
    MyAdc_StartRegular();
    return 1U;
}

static void double_on_tc(void)
{
    adc_strategy_double_pool_t *p = adc_strategy_pool_double();
    uint8_t old = p->active;
    uint8_t next = (uint8_t)(old ^ 1U);

    /* 上一块就绪缓存尚未被消费完：剩余样本被覆盖，计为丢弃 */
    if (p->ready_valid != 0U) {
        p->samples_dropped += (uint32_t)(p->ready_len - p->ready_pos);
    }

    p->ready_valid = 1U;
    p->ready_idx = old;
    p->ready_len = ADC_DOUBLE_SAMPLES;
    p->ready_pos = 0U;
    p->samples_total += ADC_DOUBLE_SAMPLES;
    p->latest_raw = p->buf[old][ADC_DOUBLE_SAMPLES - 1U];
    p->dma_wrap++;

    /* 切到另一块并重新武装 Normal DMA；ADC 连续转换保持运行 */
    p->active = next;
    MyAdc_DmaConfig(p->buf[next], ADC_DOUBLE_SAMPLES, 0U, 0U);
}

static void double_on_err(void)
{
    adc_strategy_pool_double()->dma_err++;
}

static uint16_t double_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_double_pool_t *p = adc_strategy_pool_double();
    uint16_t n = 0U;

    if (p->ready_valid == 0U) {
        return 0U;
    }
    while (n < len && p->ready_pos < p->ready_len) {
        dst[n++] = p->buf[p->ready_idx][p->ready_pos++];
    }
    if (p->ready_pos >= p->ready_len) {
        p->ready_valid = 0U;
    }
    return n;
}

static void double_flush(void)
{
    adc_strategy_double_pool_t *p = adc_strategy_pool_double();

    p->ready_valid = 0U;
    p->ready_pos = 0U;
}

static void double_clear_stats(void)
{
    adc_strategy_double_pool_t *p = adc_strategy_pool_double();

    p->samples_total = 0U;
    p->samples_dropped = 0U;
    p->dma_wrap = 0U;
    p->dma_err = 0U;
}

static void double_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_double_pool_t *p = adc_strategy_pool_double();
    uint16_t avail = (p->ready_valid != 0U)
                   ? (uint16_t)(p->ready_len - p->ready_pos) : 0U;

    adc_strategy_fill_ring_stats(out, p->samples_total, p->samples_dropped,
                                 avail, (uint16_t)(2U * ADC_DOUBLE_SAMPLES),
                                 p->latest_raw, p->latest_raw2,
                                 p->dma_wrap, p->dma_err);
}

const adc_buf_strategy_t adc_strategy_double = {
    .name        = "double",
    .mode        = ADC_MODE_DOUBLE,
    .capacity    = (uint16_t)(2U * ADC_DOUBLE_SAMPLES),
    .ram_bytes   = (uint16_t)sizeof(adc_strategy_double_pool_t),
    .init        = double_init,
    .deinit      = NULL,
    .on_dma_ht   = NULL,
    .on_dma_tc   = double_on_tc,
    .on_adc_eoc  = NULL,
    .on_tim      = NULL,
    .on_dma_err  = double_on_err,
    .poll        = NULL,
    .read        = double_read,
    .flush       = double_flush,
    .clear_stats = double_clear_stats,
    .get_stats   = double_get_stats,
};
