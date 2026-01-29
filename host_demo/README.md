## Host Demo (BLE NUS)

Python 客户端，通过 Nordic UART Service (NUS) 订阅设备端推送的数据，并可写入 CSV。

### 依赖
- Python 3.9+
- `pip install -r requirements.txt`

### 运行
```bash
python scripts/client.py --name neuralzentest --csv out.csv
# 默认开启实时双通道波形，若不需要可加 --no-plot
# 或指定地址直连
# python scripts/client.py --addr AA:BB:CC:DD:EE:FF
```

### 数据帧格式（设备 → 主机）
- `seq`: uint16 LE（序列号）
- `count`: uint8（当前帧包含的样本数，根据MTU动态调整）
- 每个样本 8 字节：`ch0` int16 LE, `ch1` int16 LE, `timestamp` uint32 LE
- **MTU交换前（默认MTU=23字节）**：
  - `count=2`，帧长 19 字节（帧头3字节 + 数据16字节）
  - 发送频率：250帧/秒
- **MTU交换后（MTU=247字节）**：
  - `count=10`，帧长 83 字节（帧头3字节 + 数据80字节）
  - 发送频率：50帧/秒
  - 吞吐量提升：3-7倍

### 注意
- **MTU交换**：固件和客户端在连接建立后会自动请求MTU交换（从23字节提升到247字节），以支持更大的数据包和更高的吞吐量。
- 手机/PC 需开启 NUS Notify；否则固件 `bt_nus_send` 会返回 `-EINVAL`。
- 固件在 TX buffer 满时会丢弃帧以保证采样实时性。查看 RTT 日志可见 `-ENOMEM`。
- 在 nRF Connect 中使用 HEX 视图查看二进制。
- **验证MTU交换**：
  - 固件端RTT日志应显示："MTU updated: TX=247 RX=247, batch_size=10"
  - Qt应用端控制台应显示："MTU已更新: 247"

