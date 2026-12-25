/**
 * @file    adc_strategy.h
 * @brief   ADC1 多采集策略接口（工厂 + 策略模式，零动态分配）
 * @details 把 LL 目录下多个 ADC 参考工程逐个适配为策略表，运行期通过
 *          adc_strategy_switch() 安全切换：
 *            POLL   <- common（软件触发、轮询 EOS、单次转换）
 *            INT    <- ADC_Interrupt_Single_Channel（EOC 中断 + 软环）
 *            RING   <- Adc_Ring_Buffer（循环 DMA + HT/TC + 软环）
 *            DOUBLE <- ADC_Double_Cache_Area（Normal DMA 双缓存乒乓）
 *            SINGLE <- DMA_Single_Cache_Area-只打印最新的 / 一下就爆（单缓存最新值）
 *            INJ    <- DMA_Single_Cache_Area-打印最新的带注入组（规则组 + 注入组）
 *            DUAL   <- Adc_Dual_Channel（规则组 2 通道扫描 + 成对软环）
 *            TIM    <- Adc_Tim_Wfi（TIM4 周期触发 + ADC 上电/采样/掉电）
 *
 *          所有策略共享一个静态 union 池；切换时先停 ADC/DMA/中断、清挂起
 *          标志、旧策略 deinit、清池，再初始化新策略。
 *          ADC 主通道固定 PA0(IN0)；双通道/注入组副通道为 PA1(IN1)。
 *          PB7 不使用（F103C8T6 的 PB7 没有 ADC 通道）。
 */

#ifndef __ADC_STRATEGY_H__
#define __ADC_STRATEGY_H__

#include <stdint.h>
#include "ring_buffer.h"
#include "My_Adc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ================= 各策略静态缓冲尺寸 ================= */
#define ADC_INT_RING_SAMPLES        2048U  /* INT：软环 2048 个 uint16 采样（约 43 ms @47.6 kHz） */
#define ADC_RING_DMA_SAMPLES        32U    /* RING：DMA 缓存 32 个采样（HT/TC 各 16） */
#define ADC_RING_SAMPLES            2048U  /* RING：软环 2048 个采样（约 43 ms @47.6 kHz） */
#define ADC_DOUBLE_SAMPLES          1024U  /* DOUBLE：A/B 各 1024 个采样（约 21.5 ms/块） */
#define ADC_SINGLE_SAMPLES          256U   /* SINGLE：单缓存 256 个采样 */
#define ADC_INJ_SAMPLES             256U   /* INJ：规则组单缓存 256 个采样 */
#define ADC_DUAL_DMA_PAIRS          32U    /* DUAL：DMA 32 对（HT/TC 各 16 对） */
#define ADC_DUAL_RING_PAIRS         1024U  /* DUAL：成对软环 1024 对（约 43 ms @23.8 kHz 对） */
#define ADC_TIM_SMOOTH_CNT          8U     /* TIM：每次触发平均 8 次 */

typedef enum {
    ADC_MODE_POLL     = 0,   /**< 轮询单次转换（common） */
    ADC_MODE_INT      = 1,   /**< EOC 中断 + 软环（ADC_Interrupt_Single_Channel） */
    ADC_MODE_RING     = 2,   /**< 循环 DMA + 软环（Adc_Ring_Buffer） */
    ADC_MODE_DOUBLE   = 3,   /**< Normal DMA 双缓存（ADC_Double_Cache_Area） */
    ADC_MODE_SINGLE   = 4,   /**< 循环 DMA 单缓存，只保留最新（DMA_Single_Cache_Area） */
    ADC_MODE_INJECTED = 5,   /**< 规则组 DMA + 注入组（打印最新的带注入组） */
    ADC_MODE_DUAL     = 6,   /**< 2 通道扫描 + 成对软环（Adc_Dual_Channel） */
    ADC_MODE_TIM      = 7,   /**< TIM4 周期触发 + ADC 低功耗（Adc_Tim_Wfi） */
    ADC_MODE_COUNT    = 8,
    ADC_MODE_NONE     = 0xFF
} adc_buf_mode_t;

/** @brief 策略统计（同时用于 OLED / 串口 / SWD 观测） */
typedef struct {
    uint32_t samples_total;      /**< 已观测到的转换样本总数（含丢弃） */
    uint32_t samples_dropped;    /**< 因缓冲满/被覆盖而丢弃的样本数 */
    uint32_t dma_wrap;           /**< DMA 回卷/换缓存次数 */
    uint32_t dma_err;            /**< DMA 传输错误次数 */
    uint32_t adc_overrun;        /**< 预留（F1 无 ADC OVR 标志，恒 0） */
    uint16_t latest_raw;         /**< 最近一次 PA0 原始值（0..4095） */
    uint16_t latest_raw2;        /**< 最近一次 PA1 原始值（双通道/注入组） */
    uint16_t latest_mv;          /**< 最近一次 PA0 电压（mV） */
    uint16_t latest_mv2;         /**< 最近一次 PA1 电压（mV） */
    uint16_t available;          /**< 当前可读样本数（最新值策略为 0/1） */
    uint16_t capacity;           /**< 策略缓冲容量（样本数） */
    uint8_t  init_ok;            /**< 1=策略已成功初始化 */
} adc_strategy_stats_t;

/**
 * @brief 统一 ADC 采集策略接口（const 函数指针表，零 malloc）
 * @note  init 在 ADC 停止状态下配置硬件并启动采集；deinit 只清软件状态。
 *        中断回调在 ADC1_2 / DMA1_Channel1 / TIM4 中断里调用，禁止阻塞。
 *        poll 在主循环调用（POLL 策略在此做一次转换，INJ 在此读注入组）。
 */
typedef struct {
    const char *name;
    uint8_t     mode;
    uint16_t    capacity;       /**< 逻辑容量（样本数） */
    uint16_t    ram_bytes;      /**< 本策略静态 RAM 估算 */

    uint8_t  (*init)(void);
    void     (*deinit)(void);
    void     (*on_dma_ht)(void);
    void     (*on_dma_tc)(void);
    void     (*on_adc_eoc)(void);
    void     (*on_tim)(void);
    void     (*on_dma_err)(void);
    void     (*poll)(void);
    uint16_t (*read)(uint16_t *dst, uint16_t len);
    void     (*flush)(void);
    void     (*clear_stats)(void);
    void     (*get_stats)(adc_strategy_stats_t *out);
} adc_buf_strategy_t;

/* 八个独立策略实例（const 表） */
extern const adc_buf_strategy_t adc_strategy_poll;
extern const adc_buf_strategy_t adc_strategy_int;
extern const adc_buf_strategy_t adc_strategy_ring;
extern const adc_buf_strategy_t adc_strategy_double;
extern const adc_buf_strategy_t adc_strategy_single;
extern const adc_buf_strategy_t adc_strategy_injected;
extern const adc_buf_strategy_t adc_strategy_dual;
extern const adc_buf_strategy_t adc_strategy_tim;

/* ================= 共享静态池（八个策略严格互斥） ================= */
typedef struct {
    uint32_t last_ms;
    uint32_t samples_total;
    uint32_t samples_consumed;
    uint16_t latest_raw;
    uint16_t latest_raw2;
    uint8_t  new_sample;
} adc_strategy_poll_pool_t;

typedef struct {
    ring_buffer_t ring;
    uint8_t  ring_storage[ADC_INT_RING_SAMPLES * 2U];
    uint32_t samples_total;
    uint32_t samples_dropped;
    uint16_t latest_raw;
    uint16_t latest_raw2;
} adc_strategy_int_pool_t;

typedef struct {
    uint16_t dma[ADC_RING_DMA_SAMPLES];
    ring_buffer_t ring;
    uint8_t  ring_storage[ADC_RING_SAMPLES * 2U];
    uint32_t samples_total;
    uint32_t samples_dropped;
    uint32_t dma_wrap;
    uint32_t dma_err;
    uint16_t latest_raw;
    uint16_t latest_raw2;
} adc_strategy_ring_pool_t;

typedef struct {
    uint16_t buf[2][ADC_DOUBLE_SAMPLES];
    uint32_t samples_total;
    uint32_t samples_dropped;
    uint32_t dma_wrap;
    uint32_t dma_err;
    uint16_t latest_raw;
    uint16_t latest_raw2;
    uint16_t ready_len;
    uint16_t ready_pos;
    uint8_t  active;
    uint8_t  ready_idx;
    uint8_t  ready_valid;
} adc_strategy_double_pool_t;

typedef struct {
    uint16_t dma[ADC_SINGLE_SAMPLES];
    uint32_t samples_total;
    uint32_t samples_consumed;
    uint32_t dma_wrap;
    uint32_t dma_err;
    uint16_t latest_raw;
    uint16_t latest_raw2;
    uint8_t  new_sample;
} adc_strategy_single_pool_t;

typedef struct {
    uint16_t dma[ADC_INJ_SAMPLES];
    uint32_t samples_total;
    uint32_t samples_consumed;
    uint32_t dma_wrap;
    uint32_t dma_err;
    uint16_t latest_raw;
    uint16_t latest_raw2;
    uint8_t  new_sample;
} adc_strategy_injected_pool_t;

typedef struct {
    uint16_t dma[2U * ADC_DUAL_DMA_PAIRS];
    ring_buffer_t ring;
    uint8_t  ring_storage[ADC_DUAL_RING_PAIRS * 4U];
    uint32_t samples_total;
    uint32_t samples_dropped;
    uint32_t dma_wrap;
    uint32_t dma_err;
    uint16_t latest_raw;
    uint16_t latest_raw2;
} adc_strategy_dual_pool_t;

typedef struct {
    uint32_t samples_total;
    uint32_t samples_consumed;
    uint32_t tick_count;
    uint16_t latest_raw;
    uint16_t latest_raw2;
    uint8_t  new_sample;
} adc_strategy_tim_pool_t;

adc_strategy_poll_pool_t     *adc_strategy_pool_poll(void);
adc_strategy_int_pool_t      *adc_strategy_pool_int(void);
adc_strategy_ring_pool_t     *adc_strategy_pool_ring(void);
adc_strategy_double_pool_t   *adc_strategy_pool_double(void);
adc_strategy_single_pool_t   *adc_strategy_pool_single(void);
adc_strategy_injected_pool_t *adc_strategy_pool_injected(void);
adc_strategy_dual_pool_t     *adc_strategy_pool_dual(void);
adc_strategy_tim_pool_t      *adc_strategy_pool_tim(void);
void adc_strategy_pool_reset(void);

/* 工厂 + 安全切换 */
const adc_buf_strategy_t *adc_strategy_get(adc_buf_mode_t mode);
uint8_t adc_strategy_switch(adc_buf_mode_t mode);
const adc_buf_strategy_t *adc_strategy_current(void);

/* 供 My_Adc / stm32f1xx_it 分发 */
void     adc_strategy_poll_run(void);
void     adc_strategy_on_dma_ht(void);
void     adc_strategy_on_dma_tc(void);
void     adc_strategy_on_adc_eoc(void);
void     adc_strategy_on_tim(void);
void     adc_strategy_on_dma_err(void);
uint16_t adc_strategy_read(uint16_t *dst, uint16_t len);
void     adc_strategy_flush(void);
void     adc_strategy_clear_stats(void);
void     adc_strategy_get_stats(adc_strategy_stats_t *out);

/* 统计填充辅助（策略文件复用） */
void adc_strategy_fill_latest_stats(adc_strategy_stats_t *out,
                                    uint32_t total, uint32_t consumed,
                                    uint8_t pending,
                                    uint16_t raw, uint16_t raw2,
                                    uint32_t wrap, uint32_t err,
                                    uint16_t capacity);
void adc_strategy_fill_ring_stats(adc_strategy_stats_t *out,
                                  uint32_t total, uint32_t dropped,
                                  uint16_t available, uint16_t capacity,
                                  uint16_t raw, uint16_t raw2,
                                  uint32_t wrap, uint32_t err);

/* ================= 运行期入口 / 板级测试邮箱 ================= */
extern volatile uint8_t  g_adc_strategy_mode;      /**< 当前生效策略 */
extern volatile uint8_t  g_adc_strategy_req;       /**< 请求切换（NONE=无） */
extern volatile uint8_t  g_adc_strategy_cmd;       /**< 命令位图 */
extern volatile uint8_t  g_adc_strategy_ack;       /**< 命令完成计数 */
extern volatile uint32_t g_adc_strategy_switch_count;
extern volatile uint8_t  g_adc_strategy_last_result;

#define ADC_STRATEGY_CMD_FLUSH_BUFFER 0x01U
#define ADC_STRATEGY_CMD_CLEAR_STATS  0x02U

/** @brief 菜单/应用发起切换请求（异步，由主循环执行） */
void adc_strategy_request(adc_buf_mode_t mode);

/** @brief 主循环任务：处理切换/Flush/Clear 请求并刷新 SWD 快照 */
void adc_strategy_task(void);

/**
 * @brief SWD 只读快照（全部 uint32，脚本按字解码）
 * @note  g_adc_bench 由主循环刷新；地址运行时从 ELF 符号解析。
 */
typedef struct {
    uint32_t samples_total;
    uint32_t samples_dropped;
    uint32_t dma_wrap;
    uint32_t dma_err;
    uint32_t adc_overrun;
    uint32_t switch_count;
    uint32_t switch_last_result;
    uint32_t active_mode;
    uint32_t req_mode;
    uint32_t cmd_ack;
    uint32_t latest_raw;
    uint32_t latest_raw2;
    uint32_t latest_mv;
    uint32_t latest_mv2;
    uint32_t available;
    uint32_t capacity;
    uint32_t init_ok;
} AdcBench_Snapshot_t;

extern AdcBench_Snapshot_t g_adc_bench;

#ifdef __cplusplus
}
#endif

#endif /* __ADC_STRATEGY_H__ */
