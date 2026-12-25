/**
 * @file    adc_strategy_tim.c
 * @brief   TIM 策略：TIM4 周期触发 + ADC 上电/采样/掉电（适配 Adc_Tim_Wfi）
 * @details 参考工程 Adc_Tim_Wfi：TIM4 1 ms 中断里把 ADC 上电、连续采 16 次
 *          求平均、再掉电。本实现按 100 Hz（10 ms）触发，每次平均 8 个样本，
 *          采样时间 55.5 cycles 以缩短 ISR；ADC 在两次触发之间保持掉电。
 *          注：参考工程虽名为 Wfi，实际代码并未执行 __WFI；本实验保留
 *          菜单/OLED/串口交互，也不进入 WFI，只保留"周期触发 + 低功耗掉电"。
 */

#include "adc_strategy.h"
#include "My_Adc.h"
#include "delay.h"
#include "stm32f1xx_ll_tim.h"

#define ADC_TIM_PERIOD_MS      10U
#define ADC_TIM_PSC            71U     /* 72 MHz / 72 = 1 MHz */
#define ADC_TIM_ARR            (ADC_TIM_PERIOD_MS * 1000U - 1U)
#define ADC_TIM_EOS_SPIN_MAX   20000U
#define ADC_TIM_OFF_SPIN_MAX   10000U

static void tim_stop_hw(void)
{
    LL_TIM_DisableCounter(MY_ADC_TIM_INSTANCE);
    LL_TIM_DisableIT_UPDATE(MY_ADC_TIM_INSTANCE);
    LL_TIM_ClearFlag_UPDATE(MY_ADC_TIM_INSTANCE);
    NVIC_ClearPendingIRQ(MY_ADC_TIM_IRQn);
}

static uint8_t tim_init(void)
{
    LL_TIM_InitTypeDef t = {0};

    MyAdc_ConfigBase();
    MyAdc_ConfigRegular(1U, 0U, 0U, LL_ADC_REG_TRIG_SOFTWARE);
    MyAdc_ConfigRegularRank(LL_ADC_REG_RANK_1, MY_ADC_CH_PRIMARY,
                            MY_ADC_SAMPLE_TIME_FAST);
    MyAdc_EnableEOSIT(0U);

    MyAdc_Start();
    /* 两次触发之间 ADC 掉电（低功耗）；首次触发时 ISR 内重新上电 */
    LL_ADC_Disable(MY_ADC_INSTANCE);
    {
        uint32_t spin = ADC_TIM_OFF_SPIN_MAX;
        while ((LL_ADC_IsEnabled(MY_ADC_INSTANCE) != 0U) && (spin-- != 0U)) {
        }
    }

    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM4);
    LL_TIM_StructInit(&t);
    t.Prescaler = ADC_TIM_PSC;
    t.CounterMode = LL_TIM_COUNTERMODE_UP;
    t.Autoreload = ADC_TIM_ARR;
    t.ClockDivision = LL_TIM_CLOCKDIVISION_DIV1;
    LL_TIM_Init(MY_ADC_TIM_INSTANCE, &t);
    LL_TIM_DisableARRPreload(MY_ADC_TIM_INSTANCE);
    LL_TIM_SetClockSource(MY_ADC_TIM_INSTANCE, LL_TIM_CLOCKSOURCE_INTERNAL);

    NVIC_SetPriority(MY_ADC_TIM_IRQn,
                     NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 3, 0));
    NVIC_EnableIRQ(MY_ADC_TIM_IRQn);

    LL_TIM_SetCounter(MY_ADC_TIM_INSTANCE, 0U);
    LL_TIM_ClearFlag_UPDATE(MY_ADC_TIM_INSTANCE);
    LL_TIM_EnableIT_UPDATE(MY_ADC_TIM_INSTANCE);
    LL_TIM_EnableCounter(MY_ADC_TIM_INSTANCE);
    return 1U;
}

static void tim_deinit(void)
{
    tim_stop_hw();
}

static void tim_on_tim(void)
{
    adc_strategy_tim_pool_t *p = adc_strategy_pool_tim();
    uint32_t sum = 0U;
    uint16_t count = 0U;
    uint32_t spin;

    if (LL_TIM_IsActiveFlag_UPDATE(MY_ADC_TIM_INSTANCE) == 0U) {
        return;
    }
    LL_TIM_ClearFlag_UPDATE(MY_ADC_TIM_INSTANCE);
    p->tick_count++;

    LL_ADC_Enable(MY_ADC_INSTANCE);
    Delay_us(2);                         /* tSTAB */

    for (uint8_t i = 0U; i < ADC_TIM_SMOOTH_CNT; i++) {
        spin = ADC_TIM_EOS_SPIN_MAX;
        LL_ADC_REG_StartConversionSWStart(MY_ADC_INSTANCE);
        while ((LL_ADC_IsActiveFlag_EOS(MY_ADC_INSTANCE) == 0U) &&
               (spin-- != 0U)) {
        }
        if (LL_ADC_IsActiveFlag_EOS(MY_ADC_INSTANCE) != 0U) {
            sum += MyAdc_ReadRegular();
            LL_ADC_ClearFlag_EOS(MY_ADC_INSTANCE);
            count++;
        }
    }

    LL_ADC_Disable(MY_ADC_INSTANCE);
    spin = ADC_TIM_OFF_SPIN_MAX;
    while ((LL_ADC_IsEnabled(MY_ADC_INSTANCE) != 0U) && (spin-- != 0U)) {
    }

    if (count > 0U) {
        p->latest_raw = (uint16_t)(sum / count);
        p->samples_total++;
        p->new_sample = 1U;
    }
}

static uint16_t tim_read(uint16_t *dst, uint16_t len)
{
    adc_strategy_tim_pool_t *p = adc_strategy_pool_tim();

    if (dst == NULL || len == 0U || p->new_sample == 0U) {
        return 0U;
    }
    dst[0] = p->latest_raw;
    p->new_sample = 0U;
    p->samples_consumed++;
    return 1U;
}

static void tim_flush(void)
{
    adc_strategy_tim_pool_t *p = adc_strategy_pool_tim();

    p->new_sample = 0U;
    p->samples_consumed = p->samples_total;
}

static void tim_clear_stats(void)
{
    adc_strategy_tim_pool_t *p = adc_strategy_pool_tim();

    p->samples_total = 0U;
    p->samples_consumed = 0U;
    p->tick_count = 0U;
}

static void tim_get_stats(adc_strategy_stats_t *out)
{
    adc_strategy_tim_pool_t *p = adc_strategy_pool_tim();

    adc_strategy_fill_latest_stats(out, p->samples_total, p->samples_consumed,
                                   p->new_sample, p->latest_raw, p->latest_raw2,
                                   0U, 0U, 1U);
}

const adc_buf_strategy_t adc_strategy_tim = {
    .name        = "tim",
    .mode        = ADC_MODE_TIM,
    .capacity    = 1U,
    .ram_bytes   = (uint16_t)sizeof(adc_strategy_tim_pool_t),
    .init        = tim_init,
    .deinit      = tim_deinit,
    .on_dma_ht   = NULL,
    .on_dma_tc   = NULL,
    .on_adc_eoc  = NULL,
    .on_tim      = tim_on_tim,
    .on_dma_err  = NULL,
    .poll        = NULL,
    .read        = tim_read,
    .flush       = tim_flush,
    .clear_stats = tim_clear_stats,
    .get_stats   = tim_get_stats,
};
