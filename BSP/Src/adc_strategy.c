/**
 * @file    adc_strategy.c
 * @brief   ADC 策略工厂、安全热切换、运行期邮箱与 SWD 快照
 * @details 切换时序（PRIMASK 临界区内，全程不可被 ADC/DMA/TIM 中断打断）：
 *            1) MyAdc_Stop()：关 ADC EOS/JEOS 中断、关 DMA1_Ch1 中断/通道、
 *               停 ADC、清 ADC/DMA 挂起标志与 NVIC 挂起位；
 *            2) 旧策略 deinit；
 *            3) 清零共享 union 池与策略统计；
 *            4) 新策略 init（基础配置 -> 策略配置 -> 上电校准 -> 启动采集）；
 *            5) 恢复 PRIMASK。
 *          切换窗口内到达的转换会丢失，故只应在主循环调用。
 */

#include "adc_strategy.h"
#include "My_Adc.h"

#include <string.h>

static const adc_buf_strategy_t *s_active;

/**
 * @brief 八个互斥策略共享的唯一静态 RAM 池
 * @note  大小由最大视图（DUAL：DMA 64 半字 + 512 B 成对软环）决定。
 *        4 字节对齐满足 STM32F1 DMA 访问。
 */
static union {
    adc_strategy_poll_pool_t     poll;
    adc_strategy_int_pool_t      int_pool;
    adc_strategy_ring_pool_t     ring;
    adc_strategy_double_pool_t   dbl;
    adc_strategy_single_pool_t   single;
    adc_strategy_injected_pool_t inj;
    adc_strategy_dual_pool_t     dual;
    adc_strategy_tim_pool_t      tim;
} s_adc_pool __attribute__((aligned(4)));

adc_strategy_poll_pool_t *adc_strategy_pool_poll(void)
{
    return &s_adc_pool.poll;
}

adc_strategy_int_pool_t *adc_strategy_pool_int(void)
{
    return &s_adc_pool.int_pool;
}

adc_strategy_ring_pool_t *adc_strategy_pool_ring(void)
{
    return &s_adc_pool.ring;
}

adc_strategy_double_pool_t *adc_strategy_pool_double(void)
{
    return &s_adc_pool.dbl;
}

adc_strategy_single_pool_t *adc_strategy_pool_single(void)
{
    return &s_adc_pool.single;
}

adc_strategy_injected_pool_t *adc_strategy_pool_injected(void)
{
    return &s_adc_pool.inj;
}

adc_strategy_dual_pool_t *adc_strategy_pool_dual(void)
{
    return &s_adc_pool.dual;
}

adc_strategy_tim_pool_t *adc_strategy_pool_tim(void)
{
    return &s_adc_pool.tim;
}

void adc_strategy_pool_reset(void)
{
    memset(&s_adc_pool, 0, sizeof(s_adc_pool));
}

volatile uint8_t  g_adc_strategy_mode = ADC_MODE_RING;
volatile uint8_t  g_adc_strategy_req = ADC_MODE_NONE;
volatile uint8_t  g_adc_strategy_cmd = 0U;
volatile uint8_t  g_adc_strategy_ack = 0U;
volatile uint32_t g_adc_strategy_switch_count = 0U;
volatile uint8_t  g_adc_strategy_last_result = 0U;

AdcBench_Snapshot_t g_adc_bench;

void adc_strategy_fill_latest_stats(adc_strategy_stats_t *out,
                                    uint32_t total, uint32_t consumed,
                                    uint8_t pending,
                                    uint16_t raw, uint16_t raw2,
                                    uint32_t wrap, uint32_t err,
                                    uint16_t capacity)
{
    uint32_t p = (pending != 0U) ? 1U : 0U;

    memset(out, 0, sizeof(*out));
    out->samples_total = total;
    out->samples_dropped = (total > (consumed + p)) ? (total - consumed - p) : 0U;
    out->dma_wrap = wrap;
    out->dma_err = err;
    out->latest_raw = raw;
    out->latest_raw2 = raw2;
    out->latest_mv = MyAdc_RawToMillivolt(raw);
    out->latest_mv2 = MyAdc_RawToMillivolt(raw2);
    out->available = (uint16_t)p;
    out->capacity = capacity;
    out->init_ok = 1U;
}

void adc_strategy_fill_ring_stats(adc_strategy_stats_t *out,
                                  uint32_t total, uint32_t dropped,
                                  uint16_t available, uint16_t capacity,
                                  uint16_t raw, uint16_t raw2,
                                  uint32_t wrap, uint32_t err)
{
    memset(out, 0, sizeof(*out));
    out->samples_total = total;
    out->samples_dropped = dropped;
    out->dma_wrap = wrap;
    out->dma_err = err;
    out->latest_raw = raw;
    out->latest_raw2 = raw2;
    out->latest_mv = MyAdc_RawToMillivolt(raw);
    out->latest_mv2 = MyAdc_RawToMillivolt(raw2);
    out->available = available;
    out->capacity = capacity;
    out->init_ok = 1U;
}

const adc_buf_strategy_t *adc_strategy_get(adc_buf_mode_t mode)
{
    switch (mode) {
    case ADC_MODE_POLL:     return &adc_strategy_poll;
    case ADC_MODE_INT:      return &adc_strategy_int;
    case ADC_MODE_RING:     return &adc_strategy_ring;
    case ADC_MODE_DOUBLE:   return &adc_strategy_double;
    case ADC_MODE_SINGLE:   return &adc_strategy_single;
    case ADC_MODE_INJECTED: return &adc_strategy_injected;
    case ADC_MODE_DUAL:     return &adc_strategy_dual;
    case ADC_MODE_TIM:      return &adc_strategy_tim;
    default:                return NULL;
    }
}

const adc_buf_strategy_t *adc_strategy_current(void)
{
    return s_active;
}

uint8_t adc_strategy_switch(adc_buf_mode_t mode)
{
    const adc_buf_strategy_t *next = adc_strategy_get(mode);
    uint32_t primask;

    if (next == NULL) {
        g_adc_strategy_last_result = 0U;
        return 0U;
    }

    primask = __get_PRIMASK();
    __disable_irq();

    if (s_active == next) {
        g_adc_strategy_mode = (uint8_t)mode;
        g_adc_strategy_last_result = 1U;
        __set_PRIMASK(primask);
        return 1U;
    }

    /* 1) 先让 ADC/DMA/TIM 彻底停止并清挂起标志 */
    MyAdc_Stop();

    /* 2~3) 旧策略 deinit -> 清共享池（统计随池清零） */
    if (s_active != NULL && s_active->deinit != NULL) {
        s_active->deinit();
    }
    adc_strategy_pool_reset();

    /* 4) 新策略初始化（内部自行配置硬件并启动采集） */
    if (next->init() != 0U) {
        s_active = next;
        g_adc_strategy_mode = (uint8_t)mode;
        g_adc_strategy_switch_count++;
        g_adc_strategy_last_result = 1U;
        __set_PRIMASK(primask);
        return 1U;
    }

    /* 初始化失败的安全兜底：回到 POLL 基线，保持采样可用 */
    g_adc_strategy_last_result = 0U;
    (void)adc_strategy_poll.init();
    s_active = &adc_strategy_poll;
    g_adc_strategy_mode = ADC_MODE_POLL;

    __set_PRIMASK(primask);
    return 0U;
}

void adc_strategy_request(adc_buf_mode_t mode)
{
    g_adc_strategy_req = (uint8_t)mode;
}

void adc_strategy_task(void)
{
    uint8_t req = g_adc_strategy_req;
    uint8_t cmd = g_adc_strategy_cmd;
    adc_strategy_stats_t ss = {0};
    const adc_buf_strategy_t *cur;

    if (req != ADC_MODE_NONE) {
        if (req < (uint8_t)ADC_MODE_COUNT) {
            (void)adc_strategy_switch((adc_buf_mode_t)req);
        } else {
            g_adc_strategy_last_result = 0U;
        }
        g_adc_strategy_req = ADC_MODE_NONE;
    }

    if (cmd != 0U) {
        if ((cmd & ADC_STRATEGY_CMD_FLUSH_BUFFER) != 0U) {
            adc_strategy_flush();
        }
        if ((cmd & ADC_STRATEGY_CMD_CLEAR_STATS) != 0U) {
            adc_strategy_clear_stats();
        }
        g_adc_strategy_cmd = 0U;
        g_adc_strategy_ack++;
    }

    cur = s_active;
    if (cur != NULL) {
        adc_strategy_get_stats(&ss);
    }

    g_adc_bench.samples_total       = ss.samples_total;
    g_adc_bench.samples_dropped     = ss.samples_dropped;
    g_adc_bench.dma_wrap            = ss.dma_wrap;
    g_adc_bench.dma_err             = ss.dma_err;
    g_adc_bench.adc_overrun         = ss.adc_overrun;
    g_adc_bench.switch_count        = g_adc_strategy_switch_count;
    g_adc_bench.switch_last_result  = g_adc_strategy_last_result;
    g_adc_bench.active_mode         = g_adc_strategy_mode;
    g_adc_bench.req_mode            = g_adc_strategy_req;
    g_adc_bench.cmd_ack             = g_adc_strategy_ack;
    g_adc_bench.latest_raw          = ss.latest_raw;
    g_adc_bench.latest_raw2         = ss.latest_raw2;
    g_adc_bench.latest_mv           = ss.latest_mv;
    g_adc_bench.latest_mv2          = ss.latest_mv2;
    g_adc_bench.available           = ss.available;
    g_adc_bench.capacity            = ss.capacity;
    g_adc_bench.init_ok             = ss.init_ok;
}

/* ================= 供 My_Adc / stm32f1xx_it 分发 ================= */

void adc_strategy_poll_run(void)
{
    if (s_active != NULL && s_active->poll != NULL) {
        s_active->poll();
    }
}

void adc_strategy_on_dma_ht(void)
{
    if (s_active != NULL && s_active->on_dma_ht != NULL) {
        s_active->on_dma_ht();
    }
}

void adc_strategy_on_dma_tc(void)
{
    if (s_active != NULL && s_active->on_dma_tc != NULL) {
        s_active->on_dma_tc();
    }
}

void adc_strategy_on_adc_eoc(void)
{
    if (s_active != NULL && s_active->on_adc_eoc != NULL) {
        s_active->on_adc_eoc();
    }
}

void adc_strategy_on_tim(void)
{
    if (s_active != NULL && s_active->on_tim != NULL) {
        s_active->on_tim();
    }
}

void adc_strategy_on_dma_err(void)
{
    if (s_active != NULL && s_active->on_dma_err != NULL) {
        s_active->on_dma_err();
    }
}

uint16_t adc_strategy_read(uint16_t *dst, uint16_t len)
{
    uint16_t n = 0U;
    uint32_t primask;

    if (dst == NULL || len == 0U) {
        return 0U;
    }
    primask = __get_PRIMASK();
    __disable_irq();
    if (s_active != NULL && s_active->read != NULL) {
        n = s_active->read(dst, len);
    }
    __set_PRIMASK(primask);
    return n;
}

void adc_strategy_flush(void)
{
    uint32_t primask = __get_PRIMASK();

    __disable_irq();
    if (s_active != NULL && s_active->flush != NULL) {
        s_active->flush();
    }
    __set_PRIMASK(primask);
}

void adc_strategy_clear_stats(void)
{
    uint32_t primask = __get_PRIMASK();

    __disable_irq();
    if (s_active != NULL && s_active->clear_stats != NULL) {
        s_active->clear_stats();
    }
    __set_PRIMASK(primask);
}

void adc_strategy_get_stats(adc_strategy_stats_t *out)
{
    uint32_t primask;

    if (out == NULL) {
        return;
    }
    primask = __get_PRIMASK();
    __disable_irq();
    if (s_active != NULL && s_active->get_stats != NULL) {
        s_active->get_stats(out);
    } else {
        memset(out, 0, sizeof(*out));
    }
    __set_PRIMASK(primask);
}
