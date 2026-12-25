/**
 * @file    app_adc_test.h
 * @brief   ADC 策略实验室应用接口（采样消费 / 自检 / 统计）
 * @details 应用层只通过 adc_strategy_* 的统一接口读样本、查询统计；
 *          不在中断里做业务逻辑。
 */

#ifndef __APP_ADC_TEST_H__
#define __APP_ADC_TEST_H__

#include <stdint.h>

typedef struct {
    volatile uint8_t  selftest_done;    /* 是否执行过自检 */
    volatile uint8_t  selftest_pass;    /* 最近一次自检结果 1=通过 */
    volatile uint16_t selftest_errors;  /* 最近一次自检错误数 */
    volatile uint32_t selftest_runs;
    volatile uint32_t selftest_passes;
    volatile uint32_t selftest_fails;

    volatile uint32_t samples_consumed; /* 应用已消费样本数（仅供参考） */
    volatile uint32_t samples_total;    /* 策略观测到的转换总数 */
    volatile uint32_t samples_dropped;  /* 策略统计的丢弃数 */
    volatile uint32_t dma_wrap;         /* DMA 回卷/换缓存次数 */
    volatile uint32_t dma_err;          /* DMA 错误次数 */

    volatile uint16_t latest_raw;       /* PA0 最新原始值 */
    volatile uint16_t latest_raw2;      /* PA1 最新原始值（双通道/注入组） */
    volatile uint16_t latest_mv;        /* PA0 最新电压 mV */
    volatile uint16_t latest_mv2;       /* PA1 最新电压 mV */
    volatile uint16_t available;        /* 策略当前可读样本数 */
    volatile uint16_t capacity;         /* 策略容量（样本数） */
    volatile uint16_t avg_raw;          /* 最近一批消费样本的平均值 */
    volatile uint32_t poll_calls;       /* 主循环 poll 调用次数 */
} AppAdcTest_Status_t;

extern AppAdcTest_Status_t g_adc_test;

/** @brief 是否消费策略样本（1=消费，0=只观察不读取，用于构造缓冲满/覆盖） */
extern volatile uint8_t g_adc_consume_enabled;

/** @brief 初始化：切到默认 RING 策略、执行一次自检、发送 FireWater 启动帧 */
void App_ADC_Test_Init(void);

/** @brief 主循环任务：策略 poll + 消费样本 + 刷新应用统计 */
void App_ADC_Test_Task(void);

/**
 * @brief 对当前策略做一次自检：25 ms 窗口内样本数必须增长，
 *        原始值/电压/容量/初始化标志必须合法
 * @return 1=通过，0=存在错误
 */
uint8_t App_ADC_Test_RunSelfTest(void);

/** @brief 开/关样本消费 */
void App_ADC_Test_SetConsume(uint8_t enable);

/** @brief 清空应用与当前策略统计（不清缓冲数据） */
void App_ADC_Test_ClearStats(void);

/** @brief 丢弃当前策略缓冲中未消费的样本 */
void App_ADC_Test_Flush(void);

#endif /* __APP_ADC_TEST_H__ */
