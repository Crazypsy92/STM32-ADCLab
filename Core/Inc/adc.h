/**
  ******************************************************************************
  * @file    adc.h
  * @brief   ADC1 基础初始化（PA0=IN0 主通道，PA1=IN1 副通道）
  * @note    本工程是 ADC 策略实验室：基础配置只负责时钟/GPIO/ADC 静态参数，
  *          连续/扫描/DMA/触发等运行期配置由各 adc_strategy_* 策略在 init 中完成。
  ******************************************************************************
  */
#ifndef __ADC_H__
#define __ADC_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

void MX_ADC1_Init(void);

#ifdef __cplusplus
}
#endif

#endif /* __ADC_H__ */
