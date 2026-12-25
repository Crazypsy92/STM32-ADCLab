# AGENTS.md — STM32-ADCLab 工程约束（长期生效）

> 适用：本仓库后续所有新会话 / 子 Agent。
> 生成日期：2026-12-24；工程名 `STM32-ADCLab`（由 `STM32-USARTLab` 改造而来）。
> 优先级：本文件 > `README.md` > 历史报告。
> `docs/hw_verify/` 中的 USART 阶段记录、`legacy/can/` 的 CAN 归档只作历史证据，
> 不作当前 ADC 固件规范。
> 验证标签：✅ 板级实测；◐ 代码/配置已核验、未上板；✗ 未实现/未验证；⚠ 条件受限。

## 1. 工程定位与硬约束

| 项目 | 事实 |
| :--- | :--- |
| MCU | STM32F103C8T6（LQFP48），64 KiB Flash / 20 KiB RAM |
| 驱动栈 | STM32 LL + 寄存器级访问；ADC 使用 `Drivers/.../stm32f1xx_ll_adc.*` |
| 系统时钟 | HSE 8 MHz → PLL ×9 → SYSCLK 72 MHz；APB1 36 MHz、APB2 72 MHz |
| ADC 时钟 | **PCLK2 / 6 = 12 MHz**（`SystemClock_Config()` 中 `LL_RCC_SetADCClockSource`；HSI 降级时 PCLK2/2 = 4 MHz） |
| ADC 引脚 | **PA0 = ADC1_IN0**（主通道，全部策略）；**PA1 = ADC1_IN1**（Dual/Injected 副通道）。**PB7 不使用**：F103C8T6 的 PB7 没有 ADC 通道 |
| 采样时间 | 239.5 cycles（约 21 µs/次，约 47.6 kHz）；TIM 策略 55.5 cycles |
| 策略 | 8 个：`poll` / `int` / `ring` / `double` / `single` / `inj` / `dual` / `tim`，运行期热切换 |
| 策略内核 | `BSP/Inc/adc_strategy.h` + `BSP/Src/adc_strategy*.c`；统一 `adc_buf_strategy_t` 函数表，零动态分配 |
| 共享池 | 八个策略互斥共享 `s_adc_pool`（`adc_strategy.c` 内 union，约 4.2 KiB，4 字节对齐） |
| 中断 | ADC1_2、DMA1_Channel1、TIM4、USART1、DMA1_Channel5 全部抢占优先级 3（不得互相打断共享状态） |
| 软环 | 复用 `BSP/Inc/ring_buffer.h`（SPSC、2 的幂容量、16-bit head/tail、无 Count/取模） |
| 串口 | USART1 PA9=TX、PA10=RX，115200 8N1；**控制台 RX 固定 Ring**（不再暴露 UART 策略切换） |
| OLED/菜单 | PB10/PB11 软件 I2C；EC11 PA6/PA7（TIM3）；EC11 按键 PB0；key1/key2 PB12/PB14；LED PC13 |
| VOFA | `raw,mv,total,drop`，10 Hz，FireWater；`plot=0/1` 开关 |
| 看门狗 | IWDG LSI/64、RLR=800 ≈ 1.28 s；主循环 `SysGuard_Feed()`；调试 halt 冻结 |
| 时钟安全 | HSE/PLL/SYSCLK 有限自旋 + 超时，失败降级 HSI 8 MHz（`g_sys_clock_degraded=1`） |
| CAN | 已整体移出构建并归档到 `legacy/can/`；不得重新编入固件（除非用户明确要求） |

### 1.1 ADC 策略修改铁律

- **切换顺序**（`adc_strategy_switch()`，PRIMASK 临界区）：
  1. `MyAdc_Stop()`：关 ADC EOS/JEOS 中断、关 DMA1_Ch1 中断/通道并等待 EN=0、停 ADC、
     清 ADC/DMA 挂起标志与 NVIC 挂起位；
  2. 旧策略 `deinit`（**必须先判空**：ring/double/single/inj/dual 的 `deinit == NULL`）；
  3. `adc_strategy_pool_reset()` 清零共享 union；
  4. 新策略 `init()`：`MyAdc_ConfigBase()` → 策略配置 → `MyAdc_Start()`（上电+校准）→ 启动 DMA/转换；
  5. 恢复 PRIMASK。
- 不得在 `DMAR`/DMA 通道仍使能时重配 ADC 或清零共享池。
- 所有策略 `init` 必须返回 1；初始化失败时 `adc_strategy_switch()` 回退到 `poll`。
- 策略函数表里的 `deinit`/`poll`/`on_*` 允许为 NULL；分发与切换路径必须判空。
- 缓冲区容量必须为 2 的幂；`ring_buffer_init()` 会校验，`ADC_*_SAMPLES` 改后同步 `adc_strategy.h` 与 README。
- **中断内禁止阻塞/延时/刷 OLED**；唯一例外：`tim` 策略在 TIM4 ISR 内做 8 次
  55.5-cycle 转换平均（约 60 µs，10 ms 一次），改它必须重新评估 USART1/DMA 响应。
- `poll` 策略在主循环每 10 ms 做一次单次转换并等待 EOS（约 21 µs 阻塞），不得在中断里调用。
- `single`/`inj`/`poll`/`tim` 是“最新值”语义：`samples_dropped = total - consumed - pending`，
  不是缓冲满计数；`ring`/`int`/`dual` 的 `samples_dropped` 是软环满拒绝数；
  `double` 的 `samples_dropped` 是就绪块被覆盖的剩余样本数。
- `ADC_DOUBLE_SAMPLES=1024` 时一个 DMA 块约 21.5 ms；`APP_ADC_SELFTEST_MS=25` 必须
  **大于**该块周期，否则 Demo 自检会误判 Double 失败。改 Double 容量必须同步自检窗口。
- 默认策略 `RING`；`ring` 软环 2048 样本（约 43 ms @47.6 kHz）用于吸收 OLED 软件 I2C
  刷新（约 40 ms/次）而不丢样本。缩小到 256 会使稳态也持续丢弃。
- `drain=0` / 菜单 `Drain` 关闭消费用于构造缓冲满；`drain=1` 恢复后允许一次瞬态丢弃，
  之后应稳态零丢弃。
- 菜单 `ADC Monitor` 页快照结构 `adc_monitor_snapshot_t` 必须与显示项一一对应，
  保持 `APP_MONITOR_MIN_REFRESH_MS = 100`；Echo 数据流期间让路逻辑必须保留。
- `ADC Mode` 切换完成后的单次强制刷新（`s_adc_mode_refresh_pending`）必须保留；
  菜单文本必须从 `adc_strategy_current()->mode` 读取实际活动策略。
- `UartCmd` 的 `mode=` 只切 ADC 策略，不得恢复 UART 策略切换；`stat?` 必须输出 ADC 统计；
  `g_uart_cmd_enabled` 默认 1（仅 SWD 台架可置 0）。
- `My_Adc.c` 的 `MyAdc_ConfigRegularRank/ConfigInjectedRank` 的 rank 参数必须是
  `uint32_t`（`LL_ADC_REG_RANK_x` 不是 8 位序号，含寄存器偏移）；改成 `uint8_t` 会截断。
- `MyAdc_ConfigBase()` 必须把 `CR1.JAUTO` 清成 `LL_ADC_INJ_TRIG_INDEPENDENT`：
  INJ 策略会置位 JAUTO（注入组随规则组自动触发），若切走时不关掉，之后每个规则组
  转换都会额外做一次注入转换，采样率从 47.6 kHz 掉到 23.8 kHz。改 `INJ` 或 `INJ_TRIG_FROM_GRP_REGULAR`
  相关代码时必须保留这一清理。
- `main.c` 中 `App_ADC_Test_Init()` 必须在 `AppMenuTest_Init()` 之后调用：菜单首次整屏
  渲染（软件 I2C 约 40 ms）期间若 ADC 已开始采集，2048 样本软环会被填满并丢弃约 4000 个启动样本。
- 不得把 `stm32f1xx_ll_adc.c` 从构建移除（`LL_ADC_Init/REG_Init/INJ_Init` 在 .c 中实现）。

### 1.2 当前资源基线（Debug，链接器口径，2026-12-24 clean build，-Og）

```
FLASH 41,288 B / 65,536 B = 63.0%   (text 39,476 + data 1,812)
RAM   14,272 B / 20,480 B = 69.7%   (data 1,812 + bss 12,460)
build/Debug/STM32-ADCLab.bin = 41,288 B
BIN SHA-256 c0c9849da3dfa1bac724a3812d0f72f71b0f1212f7c830c2e17050ee0d5ce5cc
ELF SHA-256 dc87095b20d78d4dbbb870c7d8f5c4eea0cabf2a043b8b6d31d9649add70cd56
0 error / 0 warning（arm-none-eabi-gcc 14.2.1）
```

- Debug 优化已从原 USART 工程的 `-O0` 改为 **`-Og -g3`**（`cmake/gcc-arm-none-eabi.cmake`）：
  8 个策略在 `-O0` 下 Flash 约 64.2 KiB（98%，仅剩 1.3 KiB），`-Og` 后 41,288 B。
  改优化级别必须重新记录基线。
- 绝对护栏：FLASH `≤ 52,428 B`（80%），RAM `≤ 16,384 B`（80%）。
- 单轮增量红线：FLASH `≤ +2,048 B`，RAM `≤ +512 B`；超过须拆分或量化说明。
- `build/Debug/STM32-ADCLab.bin` 必须由 `POST_BUILD` 的 objcopy 生成；禁止手工编辑 `.elf/.bin/.map`。
- 每次改动后必须执行 `cmake --build build/Debug --clean-first`，要求 0 error / 0 warning。

## 2. 验证与诚实红线

- “编译通过 / 主机单测通过” ≠ “板级实测通过”；未上板必须写 `◐ 未上板`。
- 2026-12-24 板级实测（ST-Link + CH340，`docs/hw_verify/ADC_Lab_2026-12-24/result.md`）：
  - `flash write_image` / `verify_image`：`verified 41288 bytes`；复位原因 `0x0C (PIN|SW)`，非 IWDG。
  - 串口遍历 8 策略：`mode=` 全部生效、`stat?` 读数合理、`err=0`；`drain=0` 软环满且
    `drop` 递增，`drain=1` 恢复后稳态零丢弃；`flush` 清空。
  - SWD 注入真实 EC11 菜单事件：ADC Monitor → Demo，8 阶段 `done=0xFF / fail=0 / PASS`，
    结束后恢复进入前策略（RING）。
  - OLED 显存经 `OLED_F8x16` 解码：`RING VOFA PASS`、`ADC R282 V227`、`Sts U48 D0`、
    `P:O I:O R:O D:O` / `S:O J:O U:O T:O`、`Demo PASS`。
  - **未做外部已知电压逐点校准**：PA0 悬空约 0.22~0.28 V、PA1 约 1.1 V；
    电压换算按 3300/4095 计算，未经万用表/基准源核对。
  - 物理拧动 EC11 与肉眼观感 OLED 未手测（使用 SWD 事件注入 + 显存解码）。
- 不得把单次 Pass 写成“长期稳定/量产可用”；不得编造板级数据。
- 上板验证步骤：USB-TTL 接 PA9/PA10（115200 8N1，TX↔RX 交叉共地）；
  `stat?` / `mode=` / `drain=` / `flush`；OLED ADC Monitor 页；结果放 `docs/hw_verify/` 新阶段目录。

## 3. 修改与构建门禁

- 顶层 `CMakeLists.txt` 的 `CMAKE_PROJECT_NAME` 为 `STM32-ADCLab`，产物
  `build/<Preset>/STM32-ADCLab.{elf,bin,map}`；CubeMX 工程文件为 `STM32-ADCLab.ioc`。
- 新增用户源文件必须同时加入 `CMakeLists.txt` 的 `target_sources`；
  `Core/Src` 的 CubeMX 文件加入 `cmake/stm32cubemx/CMakeLists.txt`。
- 不得把 `legacy/can/` 重新加入构建；不得删除 `docs/hw_verify/` 历史证据、
  `legacy/can/` 归档与 `docs/legacy/` 快照。
- 修改 `app_menu_test.c` 的 ADC 页显示项时，必须同步更新 `adc_monitor_snapshot_t`
  与 `adc_monitor_snapshot()`，保持 `memcmp` 能检测变化；不得在刷新路径阻塞/整屏无差别重绘。
- 修改 ADC 策略/中断/DMA 后，最低上板回归：
  1. `mode=` 遍历 8 策略，`stat?` 的 `mode` 与 `total` 增长正确、`err=0`；
  2. 菜单 Demo 8 阶段 `done=0xFF / fail=0 / PASS`，恢复原策略；
  3. `drain=0` 软环满 + `Drop` 递增，`drain=1` 后稳态零丢弃；
  4. OLED 顶行摘要/最新值/统计行/Demo 文本正确。
- 主机端单测必须继续通过：`tests/ring_buffer_test.c`（初始化校验、满/空、批量、回卷、
  随机 20 万次与参考模型比对）。
- 修改 `app_menu_test.c` 的 Echo/VOFA 联动时，保留 Echo 数据流期间 OLED 刷新让路；
  保留 `ADC Mode` 点击后的单次强制刷新；菜单文本必须读实际活动策略。
- `My_Usart` 控制台 RX 固定 Ring；如需改 UART 策略，先确认不影响 ADC 主线和 `stat?` 控制台。
- `stm32f1xx_ll_adc.h/.c` 来自 LL 参考工程；升级/替换后必须重跑 clean build 与板级回归。

## 4. 调试地址（按本次构建，重建后必须用 `arm-none-eabi-nm` 复核）

```
g_adc_bench                 0x20001388 (0x44 B = 17×uint32，ADC 策略快照)
g_adc_test                  0x200024fc (0x38 B，应用统计/自检)
g_menu_demo                 0x20001360 (0x18 B，8 阶段 Demo 状态)
s_adc_pool                  0x200013d8 (0x10a0 B，八策略共享 union)
g_adc_strategy_req          0x2000070c、g_adc_strategy_mode 0x2000070d
g_adc_consume_enabled       0x2000070e
g_uart_cmd_enabled          0x20000710 (默认 1)
g_vofa_plot_enabled         0x20000711
g_adc_strategy_last_result  0x200013cc、g_adc_strategy_switch_count 0x200013d0
g_adc_strategy_ack          0x200013d4、g_adc_strategy_cmd 0x200013d5
s_total_count               0x20000054 (EC11 累计计数，SWD 旋转注入点)
s_single_click              0x200012b9、s_long_press 0x200012b8
s_adc_mode_refresh_pending  0x2000134c
s_menu_main                 0x20001338 (0x14 B)、s_menu_ring 0x200012fc (0x14 B，ADC Monitor)
hmenu                       0x20000dec
g_oled                      0x200009ac (0x401 B；DisplayBuf[8][128] + Error)
OLED_F8x16                  0x08008c0c (0x5f0 B，OLED 显存解码字模)
g_sys_reset_cause           0x200031b4
```

- 无 ST-Link 时禁止假设地址不变；`arm-none-eabi-nm build/Debug/STM32-ADCLab.elf | grep ...` 为准。
- SWD 注入：`s_total_count` 每步 ±4（写累计值，菜单任务按 `EC11_GetDiff()` 注入）；
  `s_single_click=1` 单击；`s_long_press=1` 返回。当前 OpenOCD 会话可能占用 4444/3333；
  `gdb` attach/detach 后目标可能停在 halted，需 `resume` 再验证串口/菜单。
- OLED 文本解码：读 `g_oled.DisplayBuf` 两页拼 8×16 字模与 `OLED_F8x16` 匹配；
  顶行摘要为居中绘制（约 x=11），其余菜单行从 x=4 开始。

## 5. 工作流与安全约束

- 仅限本地文件修改、构建与本地板级调试；**未经用户明确指令，严禁 `git push`、打 tag、
  发布 release、上传远端/第三方服务**。
- 不主动联网；不拉取/覆盖远端分支；不删除历史证据、`docs/hw_verify/` 下的 CSV/日志、
  `legacy/can/` 归档。
- 硬件安全：ADC 输入 0~3.3 V，禁止超过 VDD/直接接 5 V；USART1 为 3.3 V TTL，
  接 USB-TTL 时 TX↔RX 交叉并共地；上电前确认接线。
- 若用户指令与本文件冲突，先指出冲突并请求确认；不要擅自扩大修改范围。
- 维护规则：只有完成一次可复现的 clean build（以及对应的板级/静态验证）后才允许更新
  §1.2 资源基线，并保留旧值说明日期与证据。

---

**代码入口提示**：`Core/Src/main.c` 初始化顺序为
`MX_GPIO_Init → MX_DMA_Init → MX_USART1_UART_Init → MX_ADC1_Init → MyUart_Init →
Timebase_Init → MyAdc_Init → KEY_Init → OLED → SysGuard_Init → App_USART_Test_Init →
UartCmd_Init → VofaPlot_Init → AppMenuTest_Init → App_ADC_Test_Init`；
主循环为 `SysGuard_Task → uart_strategy_task → adc_strategy_task → App_USART_Test_Task →
App_ADC_Test_Task → UartCmd_Task → VofaPlot_Task → AppMenuTest_Task → SysGuard_Feed`。
`adc_strategy_task()` 处理菜单/SWD 策略切换与 Flush/Clear 邮箱；`App_ADC_Test_Task()`
负责 `adc_strategy_poll_run()`、样本消费与统计刷新。
