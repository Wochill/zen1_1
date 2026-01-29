# 固件与上位机交互命令协议

## 概述
本文档定义了nRF固件与Qt上位机之间的命令协议，基于Nordic UART Service (NUS)进行双向通信。

## 通信方式
- **服务UUID**: `6e400001-b5a3-f393-e0a9-e50e24dcca9e`
- **TX特性UUID** (设备→上位机): `6e400003-b5a3-f393-e0a9-e50e24dcca9e` (Notify)
- **RX特性UUID** (上位机→设备): `6e400002-b5a3-f393-e0a9-e50e24dcca9e` (Write)

## 命令格式
所有命令均为ASCII文本，以换行符 `\n` 结束（可选，固件端兼容无换行符）。

### 命令列表

#### 1. 增益控制

**设置增益**
```
GAIN <ch1> <ch2>
```
- 参数: ch1, ch2 - 增益值 (360, 540, 680, 720, 1020, 1080, 1360, 1440)
- 响应: `ACK GAIN <ch1> <ch2>` 或 `ERR GAIN <reason>`
- 示例: `GAIN 540 1020`

**查询增益**
```
QUERY GAIN
```
- 响应: `ACK GAIN <ch1> <ch2>`
- 示例响应: `ACK GAIN 540 1020`

#### 2. 滤波控制

**设置滤波模式**
```
FILTER <channel> <mode> <enable>
```
- channel: 0 (通道1/CH0) 或 1 (通道2/CH1)
- mode: 0=关闭, 1=50Hz陷波, 2=100Hz低通, 3=50Hz+100Hz组合, 4=自定义
- enable: 0=禁用, 1=启用
- 响应: `ACK FILTER <channel> <mode> <enable>` 或 `ERR FILTER <reason>`
- 示例: `FILTER 0 3 1` (通道1启用50Hz+100Hz组合滤波)

**查询滤波状态**
```
QUERY FILTER
```
- 响应: `ACK FILTER <ch0_mode> <ch0_enable> <ch1_mode> <ch1_enable>`
- 示例响应: `ACK FILTER 3 1 3 1`

#### 3. 采样控制

**开始采样**
```
START SAMPLING
```
- 响应: `ACK START` 或 `ERR START <reason>`

**停止采样**
```
STOP SAMPLING
```
- 响应: `ACK STOP` 或 `ERR STOP <reason>`

**查询采样状态**
```
QUERY SAMPLING
```
- 响应: `ACK SAMPLING <status>` (1=运行中, 0=已停止)

#### 4. 设备状态查询

**查询完整设备状态**
```
QUERY STATUS
```
- 响应: `ACK STATUS <gain_ch1> <gain_ch2> <filter_ch0_mode> <filter_ch0_en> <filter_ch1_mode> <filter_ch1_en> <sampling> <ready_samples>`
- 示例: `ACK STATUS 540 1020 3 1 3 1 1 256`

**查询统计信息**
```
QUERY STATS
```
- 响应: `ACK STATS <total_samples> <ready_samples> <buffer_used> <buffer_size> <overflow_count>`
- 示例: `ACK STATS 10000 256 512 1024 0`

#### 5. 缓冲区控制

**清空缓冲区**
```
CLEAR BUFFER
```
- 响应: `ACK CLEAR` 或 `ERR CLEAR <reason>`

#### 6. LED控制（调试用）

**设置LED状态**
```
LED <led_num> <state>
```
- led_num: LED编号 (0-3)
- state: 0=关闭, 1=开启
- 响应: `ACK LED <led_num> <state>`
- 示例: `LED 0 1`

**LED闪烁**
```
LED <led_num> BLINK <duration_ms>
```
- 响应: `ACK LED <led_num> BLINK <duration_ms>`
- 示例: `LED 0 BLINK 500`

#### 7. 系统控制

**软复位**
```
RESET
```
- 响应: `ACK RESET` (随后设备重启)

**查询固件版本**
```
QUERY VERSION
```
- 响应: `ACK VERSION <version_string>`
- 示例: `ACK VERSION 1.0.0`

## 错误响应格式
```
ERR <command> <error_code> <description>
```
- error_code: 数字错误码
- description: 错误描述（可选）

错误码定义:
- 0: 未知错误
- 1: 参数错误
- 2: 不支持的命令
- 3: 执行失败
- 4: 设备忙

## 实现注意事项

1. **命令解析**: 固件端使用 `strncmp` 和 `sscanf` 解析命令
2. **响应发送**: 使用 `bt_nus_send` 发送响应，注意检查返回值
3. **线程安全**: 命令处理应在主线程或工作队列中执行
4. **超时处理**: 上位机发送命令后应等待响应，超时时间建议3秒
5. **命令队列**: 上位机可以排队发送命令，但避免过于频繁

## 扩展性

未来可以添加的命令:
- 采样率调整: `SAMPLERATE <hz>`
- 校准功能: `CALIBRATE <mode>`
- 数据记录控制: `RECORD <start|stop>`
- 高级滤波参数: `FILTER PARAM <type> <freq> <q>`
