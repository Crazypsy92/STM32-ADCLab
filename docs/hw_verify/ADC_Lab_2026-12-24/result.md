# STM32-ADCLab 板级验证结果（2026-12-24）

## 构建与资源

- 工具链：`arm-none-eabi-gcc 14.2.1`
- 命令：`cmake --preset Debug && cmake --build build/Debug --clean-first`
- 结果：**0 error / 0 warning**
- Debug 优化：`-Og -g3`（`cmake/gcc-arm-none-eabi.cmake`）。原 USART 工程为 `-O0`；
  8 个 ADC 策略在 `-O0` 下会到 64,200 B（98% Flash），改为 `-Og` 后为 41,288 B。
- 资源：`text 39,476 + data 1,812 = 41,288 B / 65,536 B = 63.0%`；
  `data 1,812 + bss 12,460 = 14,272 B / 20,480 B = 69.7%`（均 < 80% 护栏）
- 产物：
  - `build/Debug/STM32-ADCLab.bin` = 41,288 B
  - BIN SHA-256 `c0c9849da3dfa1bac724a3812d0f72f71b0f1212f7c830c2e17050ee0d5ce5cc`
  - ELF SHA-256 `dc87095b20d78d4dbbb870c7d8f5c4eea0cabf2a043b8b6d31d9649add70cd56`

## 烧录

- 现有 OpenOCD（ST-Link/V2，telnet 4444）执行
  `flash write_image erase build/Debug/STM32-ADCLab.elf`：
  `wrote 41288 bytes`、`verify_image`：`verified 41288 bytes`。
- 复位原因 `g_sys_reset_cause = 12 (0x0C = PIN|SW)`，来自烧录复位，不是 IWDG。

## 串口策略遍历（115200 8N1，CH340 /dev/ttyUSB0）

完整输出见 `serial_sweep.txt`。摘要：

| 策略 | stat? 结果要点 |
| :--- | :--- |
| poll | `mode=poll total=65 drop=0 cap=1`（100 Hz 轮询） |
| int | `mode=int total=30752 drop=0 avail=2 cap=2048` |
| ring | `mode=ring total=15424 drop=0 cap=2048 wrap=482` |
| double | `mode=double total=15360 avail=960 cap=2048 drop=0 wrap=15` |
| single | `mode=single total=15360 drop=15240 cap=256`（只保留最新，旧样本按丢弃计） |
| inj | `mode=inj raw2=1376 total=15360 drop=15241 cap=256`（PA1 注入组有独立读数） |
| dual | `mode=dual raw2=1448 total=10288 drop=0 cap=1024`（PA0/PA1 成对） |
| tim | `mode=tim total=65 drop=0 cap=1`（TIM4 100 Hz + ADC 上电/掉电） |
| ring（恢复） | `mode=ring total=15456 drop=0 avail=0 wrap=483` |

- `drain=0` 0.5 s：`avail=2048`（软环满），`drop` 递增，证明无消费者时按策略统计丢弃。
- `drain=1` 1.0 s：`avail=0`，随后 0.5 s `drop` 不再增长（稳态零丢弃）。
  恢复瞬间因 2048 样本积压 + OLED 刷新会出现一次瞬态丢弃。
- `flush`：`avail=0`。
- 所有策略 `err=0`；遍历期间无 HardFault / 无 IWDG 复位。

## 菜单 / OLED / Demo

- 通过 SWD 写 `s_total_count` / `s_single_click` 注入真实 EC11 菜单事件：
  Main Menu → ADC Monitor → Demo 单击启动。
- 8 阶段 Demo：`done_mask=0xFF`、`fail_mask=0x00`、`result=2 (PASS)`，
  结束后恢复进入前策略（`mode=2 RING`），`switch_count` 由 1 增至 10。
- OLED 显存经 `OLED_F8x16` 字模解码（SWD 读 `g_oled`）：
  - `RING VOFA PASS`（顶行摘要）
  - `ADC R282 V227`
  - `Sts U48 D0`
  - `P:O I:O R:O D:O` / `S:O J:O U:O T:O`
  - `Demo PASS`

## 诚实口径

- 以上为**板级实测**：ST-Link 烧录校验、CH340 串口指令、SWD 注入菜单事件、
  OLED 显存解码、8 策略 Demo 均通过。
- **未做外部已知电压校准**：PA0 当前为悬空/低电平输入（约 0.22~0.28 V，
  raw 约 270~330），PA1 约 1.1 V；电压换算公式按 3300 mV / 4095 计算，
  未用万用表/基准源逐点核对。
- 物理拧动 EC11 与肉眼观感 OLED 未手测；本报告使用 SWD 事件注入 + 显存解码。
- PB7 未使用（F103C8T6 的 PB7 没有 ADC 通道）；ADC 主通道 PA0(IN0)、
  副通道 PA1(IN1)。

## 补充：23:50–00:20 的二次修复（串口不出数排查）

- 现象：VOFA+ 打开串口后无显示。当时 `g_vofa_plot_enabled = 0`——上一轮串口指令
  测试的 `plot=0` 留在 RAM 里，固件没有重启；恢复 `plot=1` 后帧立即恢复。
- 修复 1（真实固件 bug）：`INJ` 策略置位 `CR1.JAUTO=1`（注入组随规则组自动触发），
  切回其他策略时未清除，导致规则组每次转换后多做一次注入转换，采样率从 47.6 kHz
  掉到 23.8 kHz、CR1 残留 0x400。现在 `MyAdc_ConfigBase()` 统一清
  `LL_ADC_INJ_TRIG_INDEPENDENT`。板级复测：INJ→RING 后 `CR1=0x0`、`samples/s=47760`。
- 修复 2：`main.c` 把 `App_ADC_Test_Init()` 移到 `AppMenuTest_Init()` 之后，
  避免 OLED 首次整屏渲染（约 40 ms）期间软环被填满丢弃约 4000 个启动样本；
  复测上电 `drop=0`。
- 修复 3（文档/行为澄清）：串口 `plot=0` 只是运行期开关，重启/烧录后恢复默认 `plot=1`。
- 当前固件（2026-12-25 00:16 复测）：上电 `vofa=1 drain=1 mode=2`，
  `s_vofa_line` 以 10 Hz 更新（约 190 B/s），VOFA+ 进程 `/proc/<pid>/io` 的 rchar
  以约 200 B/s 增长，确认帧已到达上位机。
