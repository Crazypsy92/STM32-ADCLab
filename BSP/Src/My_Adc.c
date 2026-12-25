/**
 * @file    My_Adc.c
 * @brief   ADC1 + DMA1_Channel1 底层驱动实现
 * @details 只做与策略无关的硬件操作；采样缓冲/统计由 adc_strategy_* 负责。
 *          ADC 时钟 = PCLK2/6 = 12 MHz，采样时间 239.5 cycles 时单次转换约
 *          21 us（约 47.6 kHz），与 LL 参考工程一致。
 */

#include "My_Adc.h"
#include "adc.h"
#include "adc_strategy.h"
#include "delay.h"

#include <string.h>

#define MY_ADC_DMA_SPIN_MAX   100000U

static void myadc_dma_clear_flags(void)
{
    LL_DMA_ClearFlag_GI1(MY_ADC_DMA_INSTANCE);
    LL_DMA_ClearFlag_HT1(MY_ADC_DMA_INSTANCE);
    LL_DMA_ClearFlag_TC1(MY_ADC_DMA_INSTANCE);
    LL_DMA_ClearFlag_TE1(MY_ADC_DMA_INSTANCE);
}

void MyAdc_Init(void)
{
    /* ADC1_2 与 DMA1_Channel1 同为抢占优先级 3：两者共享策略状态，
       不得互相打断（与 USART1/DMA1_Ch5 的约定一致）。 */
    NVIC_SetPriority(MY_ADC_IRQn,
                     NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 3, 0));
    NVIC_EnableIRQ(MY_ADC_IRQn);
    NVIC_SetPriority(MY_ADC_DMA_IRQn,
                     NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 3, 0));
    NVIC_EnableIRQ(MY_ADC_DMA_IRQn);

    MyAdc_Start();
}

void MyAdc_ConfigBase(void)
{
    MX_ADC1_Init();
    /* 关键：INJ 策略会把 CR1.JAUTO 置 1（注入组随规则组自动触发）。
     * 切到其它策略时若不清掉，规则组每次转换后会额外做一次注入转换，
     * 采样率会从 47.6 kHz 掉到 23.8 kHz，且注入组配置残留。 */
    LL_ADC_INJ_SetTrigAuto(MY_ADC_INSTANCE, LL_ADC_INJ_TRIG_INDEPENDENT);
}

void MyAdc_Start(void)
{
    uint32_t spin = MY_ADC_DMA_SPIN_MAX;

    LL_ADC_Enable(MY_ADC_INSTANCE);
    Delay_us(10);                       /* tSTAB：F1 上电稳定时间 */

    LL_ADC_StartCalibration(MY_ADC_INSTANCE);
    while ((LL_ADC_IsCalibrationOnGoing(MY_ADC_INSTANCE) != 0U) &&
           (spin-- != 0U)) {
    }

    LL_ADC_ClearFlag_EOS(MY_ADC_INSTANCE);
    LL_ADC_ClearFlag_JEOS(MY_ADC_INSTANCE);
}

void MyAdc_Stop(void)
{
    uint32_t spin = MY_ADC_DMA_SPIN_MAX;

    LL_ADC_DisableIT_EOS(MY_ADC_INSTANCE);
    LL_ADC_DisableIT_JEOS(MY_ADC_INSTANCE);

    LL_DMA_DisableIT_HT(MY_ADC_DMA_INSTANCE, MY_ADC_DMA_CHANNEL);
    LL_DMA_DisableIT_TC(MY_ADC_DMA_INSTANCE, MY_ADC_DMA_CHANNEL);
    LL_DMA_DisableIT_TE(MY_ADC_DMA_INSTANCE, MY_ADC_DMA_CHANNEL);
    LL_DMA_DisableChannel(MY_ADC_DMA_INSTANCE, MY_ADC_DMA_CHANNEL);
    while ((LL_DMA_IsEnabledChannel(MY_ADC_DMA_INSTANCE, MY_ADC_DMA_CHANNEL) != 0U) &&
           (spin-- != 0U)) {
    }
    myadc_dma_clear_flags();

    LL_ADC_Disable(MY_ADC_INSTANCE);
    spin = MY_ADC_DMA_SPIN_MAX;
    while ((LL_ADC_IsEnabled(MY_ADC_INSTANCE) != 0U) && (spin-- != 0U)) {
    }

    LL_ADC_ClearFlag_EOS(MY_ADC_INSTANCE);
    LL_ADC_ClearFlag_JEOS(MY_ADC_INSTANCE);
    NVIC_ClearPendingIRQ(MY_ADC_IRQn);
    NVIC_ClearPendingIRQ(MY_ADC_DMA_IRQn);
}

void MyAdc_ConfigRegular(uint8_t n_ranks, uint8_t continuous,
                         uint8_t dma, uint32_t trigger)
{
    LL_ADC_REG_InitTypeDef reg = {0};

    LL_ADC_SetSequencersScanMode(MY_ADC_INSTANCE,
                                 (n_ranks > 1U) ? LL_ADC_SEQ_SCAN_ENABLE
                                                : LL_ADC_SEQ_SCAN_DISABLE);

    reg.TriggerSource = trigger;
    reg.SequencerLength = (n_ranks > 1U) ? LL_ADC_REG_SEQ_SCAN_ENABLE_2RANKS
                                         : LL_ADC_REG_SEQ_SCAN_DISABLE;
    reg.SequencerDiscont = LL_ADC_REG_SEQ_DISCONT_DISABLE;
    reg.ContinuousMode = (continuous != 0U) ? LL_ADC_REG_CONV_CONTINUOUS
                                            : LL_ADC_REG_CONV_SINGLE;
    reg.DMATransfer = (dma != 0U) ? LL_ADC_REG_DMA_TRANSFER_UNLIMITED
                                  : LL_ADC_REG_DMA_TRANSFER_NONE;
    (void)LL_ADC_REG_Init(MY_ADC_INSTANCE, &reg);
}

void MyAdc_ConfigRegularRank(uint32_t rank, uint32_t channel, uint32_t sample_time)
{
    LL_ADC_REG_SetSequencerRanks(MY_ADC_INSTANCE, rank, channel);
    LL_ADC_SetChannelSamplingTime(MY_ADC_INSTANCE, channel, sample_time);
}

void MyAdc_ConfigInjected(uint8_t n_ranks, uint32_t trigger, uint32_t trig_auto)
{
    LL_ADC_INJ_InitTypeDef inj = {0};

    LL_ADC_SetSequencersScanMode(MY_ADC_INSTANCE,
                                 (n_ranks > 1U) ? LL_ADC_SEQ_SCAN_ENABLE
                                                : LL_ADC_SEQ_SCAN_DISABLE);

    inj.TriggerSource = trigger;
    inj.SequencerLength = (n_ranks > 1U) ? LL_ADC_INJ_SEQ_SCAN_ENABLE_2RANKS
                                         : LL_ADC_INJ_SEQ_SCAN_DISABLE;
    inj.SequencerDiscont = LL_ADC_INJ_SEQ_DISCONT_DISABLE;
    inj.TrigAuto = trig_auto;
    (void)LL_ADC_INJ_Init(MY_ADC_INSTANCE, &inj);
}

void MyAdc_ConfigInjectedRank(uint32_t rank, uint32_t channel, uint32_t sample_time)
{
    LL_ADC_INJ_SetSequencerRanks(MY_ADC_INSTANCE, rank, channel);
    LL_ADC_SetChannelSamplingTime(MY_ADC_INSTANCE, channel, sample_time);
}

void MyAdc_DmaConfig(uint16_t *buf, uint16_t len,
                     uint8_t circular, uint8_t enable_ht)
{
    DMA_TypeDef *dma = MY_ADC_DMA_INSTANCE;
    uint32_t ch = MY_ADC_DMA_CHANNEL;
    uint32_t spin = MY_ADC_DMA_SPIN_MAX;

    LL_DMA_DisableChannel(dma, ch);
    while ((LL_DMA_IsEnabledChannel(dma, ch) != 0U) && (spin-- != 0U)) {
    }

    LL_DMA_SetDataTransferDirection(dma, ch, LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
    LL_DMA_SetChannelPriorityLevel(dma, ch, LL_DMA_PRIORITY_HIGH);
    LL_DMA_SetMode(dma, ch, (circular != 0U) ? LL_DMA_MODE_CIRCULAR
                                             : LL_DMA_MODE_NORMAL);
    LL_DMA_SetPeriphIncMode(dma, ch, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(dma, ch, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(dma, ch, LL_DMA_PDATAALIGN_HALFWORD);
    LL_DMA_SetMemorySize(dma, ch, LL_DMA_MDATAALIGN_HALFWORD);
    LL_DMA_ConfigAddresses(dma, ch,
                           LL_ADC_DMA_GetRegAddr(MY_ADC_INSTANCE,
                                                 LL_ADC_DMA_REG_REGULAR_DATA),
                           (uint32_t)buf,
                           LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
    LL_DMA_SetDataLength(dma, ch, len);

    myadc_dma_clear_flags();
    if (enable_ht != 0U) {
        LL_DMA_EnableIT_HT(dma, ch);
    } else {
        LL_DMA_DisableIT_HT(dma, ch);
    }
    LL_DMA_EnableIT_TC(dma, ch);
    LL_DMA_EnableIT_TE(dma, ch);
    LL_DMA_EnableChannel(dma, ch);
}

void MyAdc_StartRegular(void)
{
    LL_ADC_REG_StartConversionSWStart(MY_ADC_INSTANCE);
}

void MyAdc_StartInjected(void)
{
    LL_ADC_INJ_StartConversionSWStart(MY_ADC_INSTANCE);
}

uint16_t MyAdc_ReadRegular(void)
{
    return LL_ADC_REG_ReadConversionData12(MY_ADC_INSTANCE);
}

uint16_t MyAdc_ReadInjected(void)
{
    return LL_ADC_INJ_ReadConversionData12(MY_ADC_INSTANCE, LL_ADC_INJ_RANK_1);
}

void MyAdc_EnableEOSIT(uint8_t enable)
{
    if (enable != 0U) {
        LL_ADC_EnableIT_EOS(MY_ADC_INSTANCE);
    } else {
        LL_ADC_DisableIT_EOS(MY_ADC_INSTANCE);
    }
}

void MyAdc_EnableJEOSIT(uint8_t enable)
{
    if (enable != 0U) {
        LL_ADC_EnableIT_JEOS(MY_ADC_INSTANCE);
    } else {
        LL_ADC_DisableIT_JEOS(MY_ADC_INSTANCE);
    }
}

uint16_t MyAdc_RawToMillivolt(uint16_t raw)
{
    return (uint16_t)(((uint32_t)raw * MY_ADC_VREF_MV) / MY_ADC_FULL_SCALE);
}

void MyAdc_AdcIRQHandler(void)
{
    if (LL_ADC_IsActiveFlag_EOS(MY_ADC_INSTANCE) != 0U) {
        LL_ADC_ClearFlag_EOS(MY_ADC_INSTANCE);
        adc_strategy_on_adc_eoc();
    }
}

void MyAdc_DmaIRQHandler(void)
{
    if (LL_DMA_IsActiveFlag_HT1(MY_ADC_DMA_INSTANCE) != 0U) {
        LL_DMA_ClearFlag_HT1(MY_ADC_DMA_INSTANCE);
        adc_strategy_on_dma_ht();
    }
    if (LL_DMA_IsActiveFlag_TC1(MY_ADC_DMA_INSTANCE) != 0U) {
        LL_DMA_ClearFlag_TC1(MY_ADC_DMA_INSTANCE);
        adc_strategy_on_dma_tc();
    }
    if (LL_DMA_IsActiveFlag_TE1(MY_ADC_DMA_INSTANCE) != 0U) {
        LL_DMA_ClearFlag_TE1(MY_ADC_DMA_INSTANCE);
        adc_strategy_on_dma_err();
    }
}
