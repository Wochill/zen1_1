# 固件-上位机交互功能实现总结

## 概述
本文档总结了已实现的固件与上位机之间的交互功能。

## 已实现功能

### 1. 增益控制 ✅
- **设置增益**: `GAIN <ch1> <ch2>`
  - 支持增益值: 360, 540, 680, 720, 1020, 1080, 1360, 1440
  - 上位机UI: SpinBox控件，可直接设置和发送
  
- **查询增益**: `QUERY GAIN`
  - 返回当前两个通道的增益值
  - 上位机UI: "查询增益"按钮

### 2. 滤波控制 ✅
- **设置滤波模式**: `FILTER <channel> <mode> <enable>`
  - channel: 0 (通道1/CH0) 或 1 (通道2/CH1)
  - mode: 0=关闭, 1=50Hz陷波, 2=100Hz低通, 3=50Hz+100Hz组合
  - enable: 0=禁用, 1=启用
  - 上位机UI: ComboBox选择模式，CheckBox启用/禁用，每通道独立控制
  
- **查询滤波状态**: `QUERY FILTER`
  - 返回两个通道的滤波模式和启用状态
  - 上位机UI: "查询滤波状态"按钮

### 3. 状态查询 ✅
- **查询完整状态**: `QUERY STATUS`
  - 返回: 增益值、滤波状态、采样状态、就绪采样数
  - 上位机UI: "查询状态"按钮
  
- **查询统计信息**: `QUERY STATS`
  - 返回: 总采样数、就绪采样数、缓冲区使用情况、溢出计数
  - 上位机UI: "查询统计"按钮

### 4. 缓冲区控制 ✅
- **清空缓冲区**: `CLEAR BUFFER`
  - 清空数据缓冲区和滤波状态
  - 上位机UI: "清空缓冲区"按钮

## 固件端实现

### 文件修改

1. **`src/iir_filter.h`** - 扩展滤波接口
   - 添加 `filter_mode_t` 枚举类型
   - 添加 `iir_filter_set_mode()` / `iir_filter_get_mode()` 函数
   - 添加 `iir_filter_reset()` 函数

2. **`src/iir_filter.c`** - 实现滤波控制
   - 添加滤波模式配置结构
   - 实现多种滤波模式（关闭、50Hz、100Hz、组合）
   - 支持按通道独立配置

3. **`src/main.c`** - 命令处理系统
   - 扩展 `nus_recv_cb()` 支持多命令解析
   - 实现所有命令处理函数:
     - `handle_gain_command()` / `handle_query_gain_command()`
     - `handle_filter_command()` / `handle_query_filter_command()`
     - `handle_query_status_command()` / `handle_query_stats_command()`
     - `handle_clear_buffer_command()`
   - 添加 `send_response()` 辅助函数

### 默认配置
- 滤波: 通道1和通道2默认启用50Hz+100Hz组合滤波
- 增益: 通道1=540, 通道2=1020 (在main函数中设置)

## 上位机端实现

### 文件修改

1. **`blerx.h` / `blerx.cpp`** - BLE命令发送
   - 添加 `sendCommand()` 通用命令发送函数
   - 添加各命令的便捷函数: `setGain()`, `queryGain()`, `setFilter()`, 等
   - 添加 `commandResponse()` 信号用于接收设备响应
   - 扩展 `parseFrame()` 支持解析命令响应文本

2. **`eegdataprocessor.h` / `eegdataprocessor.cpp`** - 数据处理与命令接口
   - 添加所有控制命令的slots
   - 添加命令信号转发机制
   - 实现 `onCommandResponse()` 处理命令响应并更新状态

3. **`main.cpp`** - 连接管理
   - 连接EEGDataProcessor的命令信号到BleReceiver的方法
   - 连接BleReceiver的响应信号到EEGDataProcessor的处理函数

4. **`Main.qml`** - 用户界面
   - 添加可折叠的控制面板
   - 增益控制: SpinBox + 设置/查询按钮
   - 滤波控制: ComboBox + CheckBox，每通道独立
   - 状态查询: 查询状态/统计按钮
   - 缓冲区控制: 清空缓冲区按钮

## 命令协议

详细协议规范请参考 `COMMAND_PROTOCOL.md`

### 命令格式
- 所有命令为ASCII文本
- 响应格式: `ACK <command> <params...>` 或 `ERR <command> <code> <description>`

### 错误处理
- 固件端: 返回ERR响应，包含错误码和描述
- 上位机端: 显示错误信息到状态栏

## 使用示例

### 上位机操作流程

1. **启动应用** → 点击"连接蓝牙"
2. **设置增益**: 
   - 在"增益控制"面板中调整SpinBox值
   - 点击"设置增益"按钮
3. **配置滤波**:
   - 选择滤波模式（关闭/50Hz/100Hz/组合）
   - 勾选"启用"复选框
   - 点击"设置"按钮
4. **查询状态**:
   - 点击"查询状态"或"查询统计"按钮
   - 状态信息显示在状态栏

## 未来扩展建议

1. **采样率控制** (如果硬件支持)
   - 命令: `SAMPLERATE <hz>`
   
2. **LED控制** (调试用)
   - 命令: `LED <num> <state>`, `LED <num> BLINK <ms>`
   
3. **数据记录控制**
   - 命令: `RECORD <start|stop>`
   
4. **校准功能**
   - 命令: `CALIBRATE <mode>`
   
5. **高级滤波参数**
   - 命令: `FILTER PARAM <type> <freq> <q>`

## 测试建议

1. **增益设置测试**: 
   - 设置不同增益值，观察波形幅度变化
   - 验证查询返回的增益值是否正确

2. **滤波功能测试**:
   - 启用/禁用滤波，观察50Hz工频干扰是否被抑制
   - 切换不同滤波模式，观察频域响应

3. **状态查询测试**:
   - 查询状态和统计信息，验证返回数据准确性
   - 观察缓冲区溢出情况

4. **错误处理测试**:
   - 发送无效命令，验证错误响应
   - 在未连接状态下发送命令，验证错误提示
