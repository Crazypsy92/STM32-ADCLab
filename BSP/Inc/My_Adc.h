/**
 * @file    My_Adc.h
 * @brief   ADC1 + DMA1_Channel1 底层驱动（LL 库，寄存器级）
 * @details 本文件只提供与"策略无关"的硬件操作：
 *          - 基础配置（由 Core/Src/adc.c 的 MX_ADC1_Init 完成）；
 *          - ADC 上电/校准/停止；
 *          - 规则组/注入组/采样时间/DMA 的配置；
 *          - ADC1_2 / DMA1_Channel1 / TIM4 中断入口到策略层的分发。
 *          采样与缓冲语义由 adc_strategy_* 策略表实现。
 *
 *          引脚：PA0 = ADC1_IN0（主通道）、PA1 = ADC1_IN1（双通道/注入组副通道）。
 *          PB7 不使用（F103C8T6 的 PB7 无 ADC 通道）。
 */

#ifndef __MY_ADC_H__
#define __MY_ADC_H__

#include "main.h"
#include "stm32f1xx_ll_adc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ================= 硬件绑定 ================= */
#define MY_ADC_INSTANCE          ADC1
#define MY_ADC_DMA_INSTANCE      DMA1
#define MY_ADC_DMA_CHANNEL       LL_DMA_CHANNEL_1
#define MY_ADC_DMA_IRQn          DMA1_Channel1_IRQn
#define MY_ADC_IRQn              ADC1_2_IRQn
#define MY_ADC_TIM_INSTANCE      TIM4
#define MY_ADC_TIM_IRQn          TIM4_IRQn

#define MY_ADC_CH_PRIMARY        LL_ADC_CHANNEL_0   /* PA0 */
#define MY_ADC_CH_SECONDARY      LL_ADC_CHANNEL_1   /* PA1 */

/* 239.5 cycles @ 12 MHz ADC clock：单次转换约 21 us，约 47.6 kHz */
#define MY_ADC_SAMPLE_TIME       LL_ADC_SAMPLINGTIME_239CYCLES_5
/* 55.5 cycles @ 12 MHz：单次转换约 5.7 us，用于 TIM 低功耗策略的短 ISR */
#define MY_ADC_SAMPLE_TIME_FAST  LL_ADC_SAMPLINGTIME_55CYCLES_5

#define MY_ADC_VREF_MV           3300U
#define MY_ADC_FULL_SCALE        4095U

/* ================= 接口 ================= */

/** @brief 使能 NVIC、ADC 上电并校准（MX_ADC1_Init 之后调用） */
void MyAdc_Init(void);

/** @brief 停止 ADC/DMA、关闭相关中断并清挂起标志（切换策略时调用） */
void MyAdc_Stop(void);

/** @brief ADC 上电 + 校准（ADC 当前必须已停止） */
void MyAdc_Start(void);

/** @brief 重新执行 MX_ADC1_Init() 的基础配置（ADC 必须已停止） */
void MyAdc_ConfigBase(void);

/**
 * @brief 配置规则组（必须在 ADC 停止状态下调用）
 * @param n_ranks    规则序列长度：1 或 2
 * @param continuous 1=连续转换，0=单次转换
 * @param dma        1=使能 ADC 规则组 DMA 请求（DMA 循环模式），0=关闭
 * @param trigger    触发源，如 LL_ADC_REG_TRIG_SOFTWARE
 */
void MyAdc_ConfigRegular(uint8_t n_ranks, uint8_t continuous,
                         uint8_t dma, uint32_t trigger);

/** @brief 配置规则组序列 rank 对应的通道与采样时间（rank 用 LL_ADC_REG_RANK_x） */
void MyAdc_ConfigRegularRank(uint32_t rank, uint32_t channel, uint32_t sample_time);

/**
 * @brief 配置注入组（必须在 ADC 停止状态下调用）
 * @param n_ranks    注入序列长度：1 或 2
 * @param trigger    触发源，如 LL_ADC_INJ_TRIG_SOFTWARE
 * @param trig_auto  LL_ADC_INJ_TRIG_INDEPENDENT / LL_ADC_INJ_TRIG_FROM_GRP_REGULAR
 */
void MyAdc_ConfigInjected(uint8_t n_ranks, uint32_t trigger, uint32_t trig_auto);

/** @brief 配置注入组序列 rank 对应的通道与采样时间（rank 用 LL_ADC_INJ_RANK_x） */
void MyAdc_ConfigInjectedRank(uint32_t rank, uint32_t channel, uint32_t sample_time);

/**
 * @brief 配置 DMA1_Channel1（ADC1 规则组数据，半字，外设不增/内存递增）
 * @param buf        内存目标缓存
 * @param len        传输长度（半字个数，即采样点数）
 * @param circular   1=循环模式，0=Normal 模式
 * @param enable_ht  1=使能半传输中断，0=关闭
 */
void MyAdc_DmaConfig(uint16_t *buf, uint16_t len,
                     uint8_t circular, uint8_t enable_ht);

/** @brief 软件启动规则组转换 */
void MyAdc_StartRegular(void);

/** @brief 软件启动注入组转换 */
void MyAdc_StartInjected(void);

/** @brief 读取规则组转换结果（12 位右对齐） */
uint16_t MyAdc_ReadRegular(void);

/** @brief 读取注入组 rank1 转换结果（12 位右对齐） */
uint16_t MyAdc_ReadInjected(void);

/** @brief 开/关规则组 EOS(EOC) 中断 */
void MyAdc_EnableEOSIT(uint8_t enable);

/** @brief 开/关注入组 JEOS(JEOC) 中断 */
void MyAdc_EnableJEOSIT(uint8_t enable);

/** @brief 原始值转毫伏（0..4095 -> 0..3300 mV） */
uint16_t MyAdc_RawToMillivolt(uint16_t raw);

/** @brief ADC1_2 中断入口（stm32f1xx_it.c 调用） */
void MyAdc_AdcIRQHandler(void);

/** @brief DMA1_Channel1 中断入口（stm32f1xx_it.c 调用） */
void MyAdc_DmaIRQHandler(void);

#ifdef __cplusplus
}
#endif

#endif /* __MY_ADC_H__ */
