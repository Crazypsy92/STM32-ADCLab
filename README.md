# STM32-ADCLab — STM32F103C8T6 ADC1 多策略采集实验工程

> 由 `STM32-USARTLab`（串口 RX 多策略实验工程）改造而来。
> 现在的主线是 **ADC1 八策略采集**：把 `/home/.../LL/On-Chip_Peripherals/ADC`
> 下的多个 LL 参考工程逐个适配成统一策略表，运行期可安全热切换，
> 并沿用原工程的 OLED 菜单、EC11、VOFA+ FireWater 与串口指令台架。
>
> **PB7 不使用**：STM32F103C8T6 的 PB7 没有 ADC 通道（仅 I2C1_SDA/TIM4_CH2/
> USART1_RX 重映射）。ADC 主通道为 **PA0 = ADC1_IN0**，双通道/注入组副通道为
> **PA1 = ADC1_IN1**。

## 1. 硬件与引脚

| 项目 | 配置 |
| :--- | :--- |
| MCU | STM32F103C8T6（LQFP48），64 KiB Flash / 20 KiB RAM |
| 系统时钟 | HSE 8 MHz → PLL ×9 → SYSCLK 72 MHz；APB1 36 MHz、APB2 72 MHz |
| ADC 时钟 | PCLK2 / 6 = **12 MHz**（F103 ADC 上限 14 MHz） |
| ADC 输入 | **PA0 = ADC1_IN0**（主通道，全部策略）；**PA1 = ADC1_IN1**（Dual/Injected 副通道） |
| 采样时间 | 239.5 cycles（约 21 µs/次，约 47.6 kHz）；TIM 策略用 55.5 cycles 以缩短 ISR |
| 串口 | USART1：PA9 = TX、PA10 = RX；115200 8N1；控制台固定 Ring 策略 |
| OLED | PB10/PB11（默认软件 I2C，地址 0x3C） |
| EC11 | PA6/PA7（TIM3 硬件编码器）；按键 PB0 |
| 其他 | key1/key2 PB12/PB14；LED PC13（低电平点亮）；PB7 空闲不用 |
| 看门狗 | IWDG LSI/64、RLR=800 ≈ 1.28 s；调试 halt 冻结 |

## 2. ADC 八策略（统一 `adc_strategy` 接口）

| 策略 | `mode=` | 来源 LL 工程 | 采集/缓冲方式 | 容量 |
| :--- | :--- | :--- | :--- | :--- |
| Poll | `poll` | `common`（`My_Adc.c`） | 软件触发单次转换，主循环 10 ms 轮询 EOS；无 DMA/中断 | 最新值 1 |
| Int | `int` | `ADC_Interrupt_Single_Channel` | ADC 连续转换 + EOS/EOC 中断，ISR 读 DR 入软环 | 2048 样本 |
| Ring | `ring` | `Adc_Ring_Buffer` | 循环 DMA 32 样本 + HT/TC 中断 + 软环 | 2048 样本 |
| Double | `double` | `ADC_Double_Cache_Area` | DMA Normal 双缓存 A/B 各 1024 样本，TC 换块 | 2048 样本 |
| Single | `single` | `DMA_Single_Cache_Area-只打印最新的` / `-一下就爆的测试程序` | 循环 DMA 单缓存 256 样本，只保留最新；旧样本计丢弃 | 256 样本 |
| Inj | `inj` | `DMA_Single_Cache_Area-打印最新的带注入组` | 规则组 PA0 DMA 单缓存 256 + 注入组 PA1 由规则组自动触发（JAUTO），JDR1 读最新 | 256 样本 |
| Dual | `dual` | `Adc_Dual_Channel` | 规则组 2 rank 扫描（PA0/PA1），循环 DMA 32 对 + 成对软环 | 1024 对 |
| Tim | `tim` | `Adc_Tim_Wfi` | TIM4 100 Hz 更新中断；每次 ADC 上电、平均 8 次、掉电 | 最新值 1 |

- 所有策略共享一个静态 union 池（约 4.2 KiB），切换时先停 ADC/DMA/TIM、
  清挂起标志、旧策略 deinit、清池，再初始化新策略。
- ADC1_2、DMA1_Channel1、TIM4、USART1、DMA1_Channel5 中断同为抢占优先级 3。
- 策略语义：`samples_total` 为观测到的转换样本数（含丢弃）；`samples_dropped`
  为缓冲满/被覆盖的样本数；最新值策略 `available` 为 0/1。
- 详细适配映射与逐工程说明见 `BSP/Src/adc_strategy_*.c` 文件头。

## 3. 目录结构（主要部分）

```
Core/Src/main.c                 初始化顺序 + 主循环
Core/Src/adc.c                  MX_ADC1_Init（PA0/PA1、ADC 静态配置）
Core/Src/stm32f1xx_it.c         ADC1_2 / DMA1_Channel1 / TIM4 / USART / DMA5 中断入口
BSP/Inc/My_Adc.h                ADC1 + DMA1_Channel1 底层接口
BSP/Src/My_Adc.c                上电/校准/规则组/注入组/DMA/中断分发
BSP/Inc/adc_strategy.h          八策略接口 + 共享池 + 快照
BSP/Src/adc_strategy.c          工厂、安全切换、任务、快照
BSP/Src/adc_strategy_*.c        八个策略实现
BSP/Inc/app_adc_test.h          采样消费/自检/统计应用
BSP/Src/app_adc_test.c
BSP/Src/app_menu_test.c         ADC Monitor 菜单页 + 8 阶段 Demo
BSP/Src/vofa_plot.c             FireWater 输出 raw,mv,total,drop
BSP/Src/uart_cmd.c              串口指令解析
BSP/Src/My_Usart.c              USART1 控制台驱动（RX 固定 Ring）
BSP/Src/ring_buffer.c           通用 SPSC 环形缓冲（ADC 软环复用）
Drivers/.../stm32f1xx_ll_adc.*  LL ADC 驱动（从参考工程补入）
tests/ring_buffer_test.c        主机端环形缓冲单测
docs/hw_verify/                 各阶段板级验证记录（含 ADC_Lab_2026-12-24）
legacy/can/                     历史 CAN 归档（不参与构建）
```

## 4. 构建与主机测试

```bash
cd /home/mythepsy92/program/Cube_MX/Cmake/STM32F103C8T6/On-Chip_Peripherals/ADC
cmake --preset Debug
cmake --build build/Debug --clean-first        # 要求 0 error / 0 warning
# 主机端环形缓冲单测
gcc -std=c11 -Wall -Wextra -O2 -I BSP/Inc tests/ring_buffer_test.c BSP/Src/ring_buffer.c -o /tmp/ring_buffer_test
/tmp/ring_buffer_test                            # ALL PASS
```

- 产物：`build/Debug/STM32-ADCLab.{elf,bin,map}`，BIN 由 `POST_BUILD` 的 objcopy 生成。
- **Debug 使用 `-Og -g3`**（`cmake/gcc-arm-none-eabi.cmake`）：8 个策略在 `-O0` 下
  Flash 约 64.2 KiB（98%），`-Og` 后 41,288 B（63%），仍可调试。
- 当前资源基线（2026-12-24 clean build，`arm-none-eabi-gcc 14.2.1`）：
  `FLASH 41,288 B / 65,536 B = 63.0%`，`RAM 14,272 B / 20,480 B = 69.7%`。

## 5. 运行与交互

### 5.1 OLED 菜单（EC11 + PB0 按键）

主菜单 → **ADC Monitor**：

- 顶屏同屏：策略摘要 `RING VOFA PASS`、`ADC R<raw> V<mv>`、`Sts U<avail> D<drop>`、
  两行 Demo 结果 `P:O I:O R:O D:O` / `S:O J:O U:O T:O`。
- `Demo`：单击顺序跑 8 个策略（每段约 1.2 s，段内做一次 25 ms 自检），
  全部通过显示 `PASS`，结束后恢复进入前策略；再击可取消。
- `ADC Mode`：单击循环 Poll → Int → Ring → Double → Single → Inj → Dual → Tim。
- `Drain`：是否消费策略样本。关掉后软环会满、`Drop` 递增，用于观察各策略溢出行为。
- `Echo` / `Vofa Plot` 互斥；`Flush` 清当前策略缓冲；`SelfTest` 重新自检；
  `Clr Stats` 清统计。
- 详细项：`Raw / mV / Raw2 / mV2 / Total / Drop / Avail / Cap / Wrap / DMA Err / Avg / Read`。

刷新沿用快照 `memcmp` + 100 ms 节流；Echo 数据流期间让路，输入事件仍可刷新。

### 5.2 串口指令（Echo=OFF 时生效，回复以 `#` 开头）

| 指令 | 作用 |
| :--- | :--- |
| `mode=poll\|int\|ring\|double\|single\|inj\|dual\|tim` | 请求切换 ADC 策略（主循环异步执行） |
| `stat?` | 返回 `#stat mode=.. raw=.. mv=.. raw2=.. total=.. drop=.. avail=.. cap=.. wrap=.. err=..` |
| `flush` | 清当前策略缓冲 |
| `drain=0\|1` | 开/关样本消费 |
| `plot=0\|1` | 开/关 VOFA+ FireWater |
| `echo=0\|1` | 开/关串口回显（与 plot 互斥） |

### 5.3 VOFA+ FireWater

每 100 ms 通过 USART1 TX 发送一行：

```
raw,mv,total,drop
```

- `raw`：PA0 最新原始值（0..4095）
- `mv`：PA0 电压（0..3300 mV）
- `total`：当前策略累计转换样本数
- `drop`：当前策略累计丢弃样本数

启动帧 `boot: 0,0,0,0\n`。TX 环空间不足时整行放弃，不拆帧。

## 6. 板级验证（2026-12-24）

详见 [`docs/hw_verify/ADC_Lab_2026-12-24/result.md`](docs/hw_verify/ADC_Lab_2026-12-24/result.md)：

- ST-Link 烧录 + `verify_image`：`verified 41288 bytes`；复位原因非 IWDG。
- 串口遍历 8 策略全部切换成功、`err=0`；`drain=0` 时软环满并递增 Drop，
  `drain=1` 恢复后稳态零丢弃；`flush` 清空。
- SWD 注入真实 EC11 菜单事件运行 8 阶段 Demo：`done=0xFF / fail=0 / PASS`，
  结束后恢复 RING。
- OLED 显存解码：`RING VOFA PASS`、`ADC R282 V227`、`Sts U48 D0`、
  `P:O I:O R:O D:O`、`S:O J:O U:O T:O`、`Demo PASS`。

**诚实口径**：以上为板级实测；**未做外部已知电压逐点校准**（PA0 悬空约
0.22~0.28 V，PA1 约 1.1 V，电压按 3300/4095 换算）；物理拧动 EC11 与肉眼
观感 OLED 未手测（本报告用 SWD 事件注入 + 显存解码）。

## 7. 历史资料

- `docs/hw_verify/`：R1~R7.1 等 USART 阶段板级证据，保留作历史记录，不再代表当前固件。
- `legacy/can/`：更早的 CAN 工程归档，不参与构建。
- `tools/hw/`：原 USART/CAN 板级脚本，文件路径已统一到 `STM32-ADCLab`，但其中
  USART/CAN 的符号地址与寄存器定义仍属历史固件，不能直接用于当前 ADC 固件；
  当前 ADC 验证以 `docs/hw_verify/ADC_Lab_2026-12-24/` 中的串口输出与 SWD 读数为准。
