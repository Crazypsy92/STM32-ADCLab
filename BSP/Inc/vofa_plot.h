/**
 * @file    vofa_plot.h
 * @brief   VOFA+ FireWater 文本协议数据输出（ADC 策略实验室）
 * @details 每 VOFA_PLOT_PERIOD_MS 通过 USART1 TX 环发送一行：
 *          "raw,mv,total,drop\n"
 *          - raw   : PA0 最新 ADC 原始值（0..4095）
 *          - mv    : PA0 最新电压（0..3300 mV）
 *          - total : 当前策略累计转换样本数
 *          - drop  : 当前策略累计丢弃样本数
 *          由 VOFA+ 选择 FireWater 引擎接收；TX 环空间不足时整行丢弃，
 *          不会拆帧阻塞。
 */

#ifndef __VOFA_PLOT_H__
#define __VOFA_PLOT_H__

#include <stdint.h>

/* 发送周期（ms）；10 Hz */
#ifndef VOFA_PLOT_PERIOD_MS
#define VOFA_PLOT_PERIOD_MS   100U
#endif

/* 默认上电即开启；OLED 监控页的 "Vofa Plot" 可随时开关 */
#ifndef VOFA_PLOT_DEFAULT_ENABLED
#define VOFA_PLOT_DEFAULT_ENABLED 1U
#endif

/** @brief 初始化模块（记录起始节拍） */
void VofaPlot_Init(void);

/** @brief 主循环任务：按周期发送一行 FireWater 数据（非阻塞） */
void VofaPlot_Task(void);

/** @brief 开/关 VOFA+ 数据流 */
void VofaPlot_SetEnabled(uint8_t enable);

/** @brief 当前是否开启 */
uint8_t VofaPlot_IsEnabled(void);

#endif /* __VOFA_PLOT_H__ */
