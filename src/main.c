/*
 * Copyright (c) 2012-2014 Wind River Systems, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdarg.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/services/nus.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/atomic.h>
#include <string.h>
#include "ks1092.h"
#include "eeg_acquisition.h"
#include "iir_filter.h"

/* 命令处理工作队列 */
#define CMD_BUFFER_SIZE 128
static char cmd_buffer[CMD_BUFFER_SIZE];
static struct k_work cmd_work;

/* 采样频率和缓冲区配置 */
#define SAMPLE_RATE_HZ 500
#define BUFFER_DEPTH 1024
#define BLOCK_SIZE 30     /* 每次处理的块大小（减少以降低主循环延迟） */

/* 调试：主循环处理与 NUS 发送统计 */
#define EEG_DEBUG_TIMING 1
#if EEG_DEBUG_TIMING
static uint32_t loop_proc_max_ms;
static uint32_t loop_proc_last_ms;
static uint32_t nus_err_nomem;
static uint32_t nus_err_einval;
static uint32_t nus_err_other;
#endif

/* BLE / NUS */
static struct bt_conn *current_conn;
static atomic_t ble_ready = ATOMIC_INIT(0);
static uint16_t seq_id;
static bool ldf_last_state = true; /* 默认视为脱落，等待首次读取后更新 */

/* MTU 交换相关 */
static uint16_t current_mtu = 23;  /* 当前MTU值，默认23字节 */
static uint8_t nus_batch_size = 3;  /* 动态批次大小，根据MTU调整 */

/* 关机功能相关 */
#define POWER_OFF_PIN 16  /* GPIO16: PWROnOff */
#define DETKEY_PIN 12     /* GPIO12: detkey */
#define POWER_OFF_DELAY_MS 1000  /* 高电平超过1秒后关机 */
static const struct device *gpio0_dev;
static struct k_timer power_off_timer;
static volatile bool power_off_timer_active = false;

/* NUS 发送打包 */
/* 注意：批次大小现在根据MTU动态调整
 * - 默认MTU=23时，使用nus_batch_size=2（19字节）
 * - MTU=247时，使用nus_batch_size=20（163字节）
 * 使用动态数组，最大支持20个样本 */
#define NUS_BATCH_SIZE_MAX 20
struct nus_frame {
	uint16_t seq;
	uint8_t count;
	struct eeg_sample samples[NUS_BATCH_SIZE_MAX];
} __packed;

/* BLE 回调 */
static void connected_cb(struct bt_conn *conn, uint8_t err)
{
	if (err) {
		printk("BLE connect failed: 0x%02x\n", err);
		return;
	}
	current_conn = bt_conn_ref(conn);
	atomic_set(&ble_ready, 1);
	printk("BLE connected\n");
	
	/* 注意：作为BLE外设（Peripheral），MTU交换由客户端（Central）发起
	 * 我们只需要在gatt_mtu_updated回调中响应MTU更新
	 * MTU值已在prj.conf中通过CONFIG_BT_L2CAP_TX_MTU=247配置
	 * 客户端（Qt应用）会通过requestMtu(247)发起MTU交换 */
	/* 初始化默认MTU和批次大小 */
	current_mtu = 23;
	nus_batch_size = 2;  /* 默认MTU下使用2个样本/包 */
}

static void disconnected_cb(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(reason);
	atomic_set(&ble_ready, 0);
	if (current_conn) {
		bt_conn_unref(current_conn);
		current_conn = NULL;
	}
	/* 断开连接后重置MTU和批次大小 */
	current_mtu = 23;
	nus_batch_size = 3;
	printk("BLE disconnected\n");
}

/* GATT回调 - MTU更新 */
/* 注意：如果固件无法启动，可以在prj.conf中添加 CONFIG_BT_DISABLE_MTU_CALLBACK=y 来禁用MTU回调功能 */
#if !defined(CONFIG_BT_DISABLE_MTU_CALLBACK) && !defined(DISABLE_MTU_CALLBACK)
static void gatt_mtu_updated(struct bt_conn *conn, uint16_t tx, uint16_t rx)
{
	current_mtu = tx;  /* 使用TX MTU（发送方向） */
	/* 计算最大批次大小：帧头3字节（seq:2 + count:1），每样本8字节 */
	uint8_t max_batch = (current_mtu >= 3) ? (current_mtu - 3) / 8 : 1;
	/* 限制最大批次大小为20，避免帧过大 */
	nus_batch_size = (max_batch > NUS_BATCH_SIZE_MAX) ? NUS_BATCH_SIZE_MAX : max_batch;
	printk("MTU updated: TX=%u RX=%u, batch_size=%u (max_calc=%u)\n",
	       tx, rx, nus_batch_size, max_batch);
}
#endif

static struct bt_gatt_cb gatt_callbacks = {
#if !defined(CONFIG_BT_DISABLE_MTU_CALLBACK) && !defined(DISABLE_MTU_CALLBACK)
	.att_mtu_updated = gatt_mtu_updated,
#endif
};

static struct bt_conn_cb conn_callbacks = {
	.connected = connected_cb,
	.disconnected = disconnected_cb,
};

/* NUS 服务 UUID: 6E400001-B5A3-F393-E0A9-E50E24DCCA9E（小端） */
static const uint8_t ad_flags = BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR;
static const uint8_t nus_uuid[] = {
	0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
	0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e,
};
static const struct bt_data ad[] = {
	BT_DATA(BT_DATA_FLAGS, &ad_flags, sizeof(ad_flags)),
	BT_DATA(BT_DATA_UUID128_ALL, nus_uuid, sizeof(nus_uuid)),
};

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static int start_advertising(void)
{
	int err = bt_le_adv_start(BT_LE_ADV_CONN, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
	if (err) {
		printk("Advertising start failed: %d\n", err);
		return err;
	}

	printk("Advertising as '%s'\n", CONFIG_BT_DEVICE_NAME);
	return 0;
}

/* 发送响应给上位机 */
static void send_response(const char *fmt, ...)
{
	if (!atomic_get(&ble_ready) || !current_conn) {
		return;
	}
	
	char buf[128];
	va_list args;
	va_start(args, fmt);
	int n = vsnprintk(buf, sizeof(buf), fmt, args);
	va_end(args);
	
	if (n > 0 && n < sizeof(buf)) {
		bt_nus_send(current_conn, (uint8_t *)buf, (uint16_t)n);
	}
}

/* 解析增益命令："GAIN ch1 ch2" 例如 "GAIN 540 1020" */
static void handle_gain_command(const char *cmd, uint16_t len)
{
	int ch1 = 0, ch2 = 0;
	if (len >= 4 && strncmp(cmd, "GAIN", 4) == 0 && sscanf(cmd, "GAIN %d %d", &ch1, &ch2) == 2) {
		uint8_t g1 = ks1092_value_to_gain(ch1, 1);
		uint8_t g2 = ks1092_value_to_gain(ch2, 2);
		if (g1 != 0xFF && g2 != 0xFF) {
			if (ks1092_set_gain(1, g1) == 0 && ks1092_set_gain(2, g2) == 0) {
				printk("Set gain ch1=%d ch2=%d\n", ch1, ch2);
				send_response("ACK GAIN %d %d", ch1, ch2);
			} else {
				printk("Set gain failed\n");
				send_response("ERR GAIN 3 Set failed");
			}
		} else {
			printk("Invalid gain values\n");
			send_response("ERR GAIN 1 Invalid gain values");
		}
	}
}

/* 查询增益命令："QUERY GAIN" */
static void handle_query_gain_command(const char *cmd, uint16_t len)
{
	if (len >= 10 && strncmp(cmd, "QUERY GAIN", 10) == 0) {
		uint8_t g1, g2;
		if (ks1092_get_gain(1, &g1) == 0 && ks1092_get_gain(2, &g2) == 0) {
			uint16_t v1 = ks1092_gain_to_value(g1);
			uint16_t v2 = ks1092_gain_to_value(g2);
			send_response("ACK GAIN %d %d", v1, v2);
		} else {
			send_response("ERR GAIN 3 Read failed");
		}
	}
}

/* 滤波控制命令："FILTER <channel> <mode> <enable>" */
static void handle_filter_command(const char *cmd, uint16_t len)
{
	int channel = -1, mode = -1, enable = -1;
	if (len >= 6 && strncmp(cmd, "FILTER", 6) == 0) {
		if (sscanf(cmd, "FILTER %d %d %d", &channel, &mode, &enable) == 3) {
			if (channel >= 0 && channel < 2 && mode >= 0 && mode < FILTER_MODE_COUNT) {
				if (iir_filter_set_mode(channel, (filter_mode_t)mode, enable != 0) == 0) {
					printk("Set filter ch%d mode=%d enable=%d\n", channel, mode, enable);
					send_response("ACK FILTER %d %d %d", channel, mode, enable);
				} else {
					send_response("ERR FILTER 3 Set failed");
				}
			} else {
				send_response("ERR FILTER 1 Invalid parameters");
			}
		}
	}
}

/* 查询滤波状态命令："QUERY FILTER" */
static void handle_query_filter_command(const char *cmd, uint16_t len)
{
	if (len >= 12 && strncmp(cmd, "QUERY FILTER", 12) == 0) {
		filter_mode_t mode0, mode1;
		bool en0, en1;
		if (iir_filter_get_mode(0, &mode0, &en0) == 0 &&
		    iir_filter_get_mode(1, &mode1, &en1) == 0) {
			send_response("ACK FILTER %d %d %d %d", mode0, en0 ? 1 : 0, mode1, en1 ? 1 : 0);
		} else {
			send_response("ERR FILTER 3 Read failed");
		}
	}
}

/* 查询状态命令："QUERY STATUS" */
static void handle_query_status_command(const char *cmd, uint16_t len)
{
	if (len >= 12 && strncmp(cmd, "QUERY STATUS", 12) == 0) {
		uint8_t g1, g2;
		filter_mode_t mode0, mode1;
		bool en0, en1;
		bool lead_off = true;
		uint32_t ready_count = eeg_acquisition_get_ready_count();
		
		if (ks1092_get_gain(1, &g1) == 0 && ks1092_get_gain(2, &g2) == 0 &&
		    iir_filter_get_mode(0, &mode0, &en0) == 0 &&
		    iir_filter_get_mode(1, &mode1, &en1) == 0 &&
		    ks1092_get_ldf(&lead_off) == 0) {
			uint16_t v1 = ks1092_gain_to_value(g1);
			uint16_t v2 = ks1092_gain_to_value(g2);
			send_response("ACK STATUS %d %d %d %d %d %d %d %u",
				      v1, v2, mode0, en0 ? 1 : 0, mode1, en1 ? 1 : 0,
				      lead_off ? 1 : 0, ready_count);
		} else {
			send_response("ERR STATUS 3 Read failed");
		}
	}
}

/* 查询统计信息命令："QUERY STATS" */
static void handle_query_stats_command(const char *cmd, uint16_t len)
{
	if (len >= 11 && strncmp(cmd, "QUERY STATS", 11) == 0) {
		struct eeg_stats stats;
		eeg_acquisition_get_stats(&stats);
		send_response("ACK STATS %u %u %u %u %u",
			      stats.total_samples, stats.ready_samples,
			      stats.buffer_used, stats.buffer_size, stats.overflow_count);
	}
}

/* 复位 KS1092 命令："RESET KS1092" */
static void handle_reset_ks1092_command(const char *cmd, uint16_t len)
{
	ARG_UNUSED(cmd);

	if (len >= 12 && strncmp(cmd, "RESET KS1092", 12) == 0) {
		int ret = ks1092_reset();
		if (ret == 0) {
			printk("KS1092 reset via BLE command\n");
			send_response("ACK RESET KS1092");
		} else {
			printk("KS1092 reset failed: %d\n", ret);
			send_response("ERR RESET 3 KS1092 reset failed");
		}
	}
}

/* 清空缓冲区命令："CLEAR BUFFER" */
static void handle_clear_buffer_command(const char *cmd, uint16_t len)
{
	if (len >= 12 && strncmp(cmd, "CLEAR BUFFER", 12) == 0) {
		eeg_acquisition_clear_buffer();
		iir_filter_reset(0);
		iir_filter_reset(1);
		printk("Buffer cleared\n");
		send_response("ACK CLEAR");
	}
}

/* 工作队列处理函数：在实际的系统线程上下文中执行命令处理 */
static void cmd_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	
	int cmd_len = strlen(cmd_buffer);
	
	/* 根据命令前缀分发处理 */
	if (strncmp(cmd_buffer, "GAIN ", 5) == 0) {
		handle_gain_command(cmd_buffer, cmd_len);
	} else if (strncmp(cmd_buffer, "QUERY GAIN", 10) == 0) {
		handle_query_gain_command(cmd_buffer, cmd_len);
	} else if (strncmp(cmd_buffer, "FILTER ", 7) == 0) {
		handle_filter_command(cmd_buffer, cmd_len);
	} else if (strncmp(cmd_buffer, "QUERY FILTER", 12) == 0) {
		handle_query_filter_command(cmd_buffer, cmd_len);
	} else if (strncmp(cmd_buffer, "QUERY STATUS", 12) == 0) {
		handle_query_status_command(cmd_buffer, cmd_len);
	} else if (strncmp(cmd_buffer, "QUERY STATS", 11) == 0) {
		handle_query_stats_command(cmd_buffer, cmd_len);
	} else if (strncmp(cmd_buffer, "CLEAR BUFFER", 12) == 0) {
		handle_clear_buffer_command(cmd_buffer, cmd_len);
	} else if (strncmp(cmd_buffer, "RESET KS1092", 12) == 0) {
		handle_reset_ks1092_command(cmd_buffer, cmd_len);
	} else {
		printk("Unknown command: %s\n", cmd_buffer);
		send_response("ERR UNKNOWN 2 Unknown command");
	}
}

/* 接收下行命令：通过 NUS 写入 */
static void nus_recv_cb(struct bt_conn *conn, const void *data, uint16_t len, void *ctx)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(ctx);
	
	/* BLE回调中只保存命令到缓冲区，不执行处理 */
	/* 确保字符串以null结尾 */
	int cmd_len = MIN(len, CMD_BUFFER_SIZE - 1);
	memcpy(cmd_buffer, data, cmd_len);
	cmd_buffer[cmd_len] = '\0';
	
	/* 移除可能的换行符 */
	if (cmd_len > 0 && cmd_buffer[cmd_len - 1] == '\n') {
		cmd_buffer[cmd_len - 1] = '\0';
		cmd_len--;
	}
	if (cmd_len > 0 && cmd_buffer[cmd_len - 1] == '\r') {
		cmd_buffer[cmd_len - 1] = '\0';
		cmd_len--;
	}
	
	/* 提交工作项到系统工作队列，延迟执行命令处理 */
	/* 这样可以在系统线程上下文中安全执行阻塞操作（如k_msleep、SPI） */
	k_work_submit(&cmd_work);
}

static struct bt_nus_cb nus_callbacks = {
	.received = nus_recv_cb,
};

/* 关机函数：将 GPIO16 置为低电平，关闭电源 */
static void power_off(void)
{
	if (gpio0_dev && device_is_ready(gpio0_dev)) {
		printk("Power off: Setting P0.%d to LOW\n", POWER_OFF_PIN);
		gpio_pin_set_raw(gpio0_dev, POWER_OFF_PIN, 0);
		/* 给一点时间让电源关闭 */
		k_msleep(100);
	}
}

/* 定时器到期回调：检查 GPIO12 是否仍然是高电平，如果是则关机 */
static void power_off_timer_handler(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	
	if (!gpio0_dev || !device_is_ready(gpio0_dev)) {
		power_off_timer_active = false;
		return;
	}
	
	/* 检查 GPIO12 当前状态 */
	int pin_val = gpio_pin_get_raw(gpio0_dev, DETKEY_PIN);
	if (pin_val > 0) {
		/* 仍然是高电平，执行关机 */
		printk("DETKEY held high for 1s, powering off...\n");
		power_off();
	} else {
		/* 已经变为低电平，取消关机 */
		printk("DETKEY released, canceling power off\n");
	}
	
	power_off_timer_active = false;
}

/* GPIO12 中断回调：检测按键状态变化 */
static void detkey_isr_handler(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	
	if (!gpio0_dev || !device_is_ready(gpio0_dev)) {
		return;
	}
	
	/* 读取 GPIO12 当前状态 */
	int pin_val = gpio_pin_get_raw(gpio0_dev, DETKEY_PIN);
	
	if (pin_val > 0) {
		/* 变为高电平，启动定时器 */
		if (!power_off_timer_active) {
			printk("DETKEY pressed, starting power-off timer\n");
			k_timer_start(&power_off_timer, K_MSEC(POWER_OFF_DELAY_MS), K_NO_WAIT);
			power_off_timer_active = true;
		}
	} else {
		/* 变为低电平，停止定时器 */
		if (power_off_timer_active) {
			printk("DETKEY released, stopping power-off timer\n");
			k_timer_stop(&power_off_timer);
			power_off_timer_active = false;
		}
	}
}

static int ble_init(void)
{
	int err = bt_enable(NULL);
	if (err) {
		printk("BT enable failed: %d\n", err);
		return err;
	}

	bt_conn_cb_register(&conn_callbacks);
	
	/* 注册GATT回调（包括MTU更新回调）
	 * 注意：bt_gatt_cb_register() 返回 void，无法检查错误
	 * 如果MTU回调不支持，回调函数不会被调用，但固件仍可正常运行
	 */
	bt_gatt_cb_register(&gatt_callbacks);
	printk("GATT callbacks registered\n");

	err = bt_nus_cb_register(&nus_callbacks, NULL);
	if (err) {
		printk("NUS cb register failed: %d\n", err);
		return err;
	}

	err = start_advertising();
	if (err) {
		return err;
	}

	printk("BLE/NUS ready, waiting for connection...\n");
	return 0;
}

int main(void)
{
	printf("Hello World! %s\n", CONFIG_BOARD_TARGET);

	/* 获取 GPIO0 设备 */
	gpio0_dev = DEVICE_DT_GET(DT_NODELABEL(gpio0));
	if (!device_is_ready(gpio0_dev)) {
		printk("gpio0 device not ready\n");
		return -1;
	}

	/* 在程序一开始将 GPIO16 (PWROnOff) 配置为上拉输出高电平，确保电池自锁 */
	int ret = gpio_pin_configure(gpio0_dev, POWER_OFF_PIN,
				     GPIO_OUTPUT_HIGH | GPIO_PULL_UP);
	if (ret != 0) {
		printk("Failed to configure PWROnOff (P0.%d): %d\n", POWER_OFF_PIN, ret);
		return -1;
	}
	printk("PWROnOff (P0.%d) configured as output HIGH\n", POWER_OFF_PIN);

	/* 配置 GPIO12 (detkey) 为输入，带中断，用于检测关机按键 */
	ret = gpio_pin_configure(gpio0_dev, DETKEY_PIN, GPIO_INPUT | GPIO_PULL_DOWN);
	if (ret != 0) {
		printk("Failed to configure DETKEY (P0.%d): %d\n", DETKEY_PIN, ret);
		return -1;
	}

	/* 配置 GPIO12 中断：双边沿触发，用于检测按键按下和释放 */
	static struct gpio_callback detkey_cb;
	gpio_init_callback(&detkey_cb, detkey_isr_handler, BIT(DETKEY_PIN));
	ret = gpio_add_callback(gpio0_dev, &detkey_cb);
	if (ret != 0) {
		printk("Failed to add DETKEY callback: %d\n", ret);
		return -1;
	}

	/* 使能 GPIO12 中断：双边沿触发 */
	ret = gpio_pin_interrupt_configure(gpio0_dev, DETKEY_PIN, GPIO_INT_EDGE_BOTH);
	if (ret != 0) {
		printk("Failed to configure DETKEY interrupt: %d\n", ret);
		return -1;
	}
	printk("DETKEY (P0.%d) configured as input with interrupt\n", DETKEY_PIN);

	/* 初始化关机定时器 */
	k_timer_init(&power_off_timer, power_off_timer_handler, NULL);
	printk("Power-off timer initialized\n");

	/* 初始化滤波模块（初始化互斥锁） */
	if (iir_filter_init() != 0) {
		printf("IIR filter init failed\n");
		return -1;
	}
	printf("IIR filter initialized\n");

	/* 初始化命令处理工作队列 */
	k_work_init(&cmd_work, cmd_work_handler);
	printf("Command work queue initialized\n");

	/* 初始化 KS1092 */
	if (ks1092_init() != 0) {
		printf("KS1092 initialization failed!\n");
		return -1;
	}
	printf("KS1092 initialized successfully\n");

	/* 初始化 EEG 采集模块 */
	if (eeg_acquisition_init(SAMPLE_RATE_HZ, BUFFER_DEPTH) != 0) {
		printf("EEG acquisition init failed\n");
		return -1;
	}
	printf("EEG acquisition initialized\n");

	if (ble_init() != 0) {
		printf("BLE init failed\n");
		return -1;
	}

	/* 示例：设置通道1增益为 540 */
	printf("Setting channel 1 gain to 540...\n");
	if (ks1092_set_gain(1, KS1092_GAIN1_540) == 0) {
		printf("Channel 1 gain set successfully\n");
	} else {
		printf("Failed to set channel 1 gain\n");
	}

	/* 等待设置生效，再读取寄存器 */
	k_msleep(10);

	/* 示例：查询通道1增益 */
	uint8_t gain;
	if (ks1092_get_gain(1, &gain) == 0) {
		uint16_t gain_value = ks1092_gain_to_value(gain);
		printf("Channel 1 current gain: %d\n", gain_value);
	} else {
		printf("Failed to read channel 1 gain\n");
	}

	/* 示例：设置通道2增益为 1020 */
	printf("Setting channel 2 gain to 1020...\n");
	if (ks1092_set_gain(2, KS1092_GAIN2_1020) == 0) {
		printf("Channel 2 gain set successfully\n");
	} else {
		printf("Failed to set channel 2 gain\n");
	}

	/* 等待设置生效，再读取寄存器 */
	k_msleep(10);

	/* 示例：查询通道2增益 */
	if (ks1092_get_gain(2, &gain) == 0) {
		uint16_t gain_value = ks1092_gain_to_value(gain);
		printf("Channel 2 current gain: %d\n", gain_value);
	} else {
		printf("Failed to read channel 2 gain\n");
	}

	/* 启动 EEG 数据采集（不使用回调，通过轮询读取） */
	if (eeg_acquisition_start(NULL, NULL) != 0) {
		printf("EEG acquisition start failed\n");
		return -1;
	}
	
	/* 主循环：处理采样数据并实时输出 */
	uint32_t last_print_time = 0;
	uint32_t print_interval_ms = 1000; /* 统计打印周期，减少刷新频率 */
	uint32_t sample_print_count = 0;  /* 采样打印计数 */
	const uint32_t sample_log_step = 200; /* 每多少个采样打印一次示例 */
	struct nus_frame frame = {0};
	
	while (1) {
		uint32_t loop_start = k_uptime_get_32();

		uint32_t ready_count = eeg_acquisition_get_ready_count();
		
		if (ready_count > 0) {
			/* 每轮处理不超过 BLOCK_SIZE，避免长时间占用 */
			uint32_t to_process = MIN(ready_count, BLOCK_SIZE);

			for (uint32_t i = 0; i < to_process; i++) {
				struct eeg_sample sample;
				
				/* 从缓冲区读取一个采样 */
				if (!eeg_acquisition_read_sample(&sample)) {
					break;
				}
				
				/* 滤波（复用 KS108X&KS109X 的 50Hz+100Hz IIR） */
				float ch0_f = ks_filter((float)sample.ch0);
				float ch1_f = ks_filter1((float)sample.ch1);
				/* 将滤波结果写回，后续按原协议打包发送 */
				sample.ch0 = (int16_t)ch0_f;
				sample.ch1 = (int16_t)ch1_f;

				/* 打印示例采样 */
					if (sample_print_count % sample_log_step == 0) {
						printk("Sample[%d]: CH0=%d, CH1=%d, TS=%u\n",
						       sample_print_count,
					       sample.ch0,
					       sample.ch1,
					       sample.timestamp);
					}
					sample_print_count++;

				/* 打包到 NUS 帧 */
				frame.samples[frame.count] = sample;
					frame.count++;
				
				/* 满一帧后发送（使用动态批次大小） */
				if (frame.count >= nus_batch_size) {
					if (atomic_get(&ble_ready) && current_conn) {
						frame.seq = seq_id++;
						uint16_t payload_len = sizeof(frame.seq) + sizeof(frame.count) +
							frame.count * sizeof(struct eeg_sample);
						int err = bt_nus_send(current_conn,
								      (uint8_t *)&frame,
								      payload_len);
						if (err) {
							switch (err) {
							case -ENOMEM:
								/* TX buffer满，直接丢弃本帧以保证采样线程不被阻塞 */
#if EEG_DEBUG_TIMING
								nus_err_nomem++;
#endif
								break;
							case -EINVAL:
								/* 可能未打开 notify 或连接无效，丢弃帧 */
#if EEG_DEBUG_TIMING
								nus_err_einval++;
#endif
								break;
							default:
#if EEG_DEBUG_TIMING
								nus_err_other++;
#endif
								printk("NUS send err: %d\n", err);
								break;
							}
						}
					}
					frame.count = 0;
				}
			}
		} else {
			/* 缓冲区空时再休眠，避免有数据时落后 */
			k_msleep(5);
		}

		/* 监测 LDF/FR 状态变化，直接通过 NUS 文本上报 */
		bool ldf_state = true;
		if (ks1092_get_ldf(&ldf_state) == 0 && ldf_state != ldf_last_state) {
			ldf_last_state = ldf_state;
			if (atomic_get(&ble_ready) && current_conn) {
				send_response("ACK LDF %d", ldf_state ? 1 : 0);
			}
			printk("LDF state changed: %s\n", ldf_state ? "LEAD OFF" : "CONNECTED");
		}
		
		/* 定期打印统计信息 */
		uint32_t now = k_uptime_get_32();

#if EEG_DEBUG_TIMING
		loop_proc_last_ms = now - loop_start;
		if (loop_proc_last_ms > loop_proc_max_ms) {
			loop_proc_max_ms = loop_proc_last_ms;
		}
#endif

		if (now - last_print_time >= print_interval_ms) {
			struct eeg_stats stats;
			eeg_acquisition_get_stats(&stats);
			
			printk("\r[Stats] Total=%u Ready=%u blk=%d delay=%ums "
			       "Buf=%u/%u Overflow=%u BLE=%ld",
			       stats.total_samples, stats.ready_samples, BLOCK_SIZE,
			       (stats.ready_samples * 1000) / SAMPLE_RATE_HZ,
			       stats.buffer_used, stats.buffer_size, stats.overflow_count,
			       (long)atomic_get(&ble_ready));

#if EEG_DEBUG_TIMING
			printk(" | loop_last=%ums loop_max=%ums NUSerr:NM=%u IV=%u OT=%u",
			       loop_proc_last_ms, loop_proc_max_ms,
			       nus_err_nomem, nus_err_einval, nus_err_other);
#endif

			last_print_time = now;
		}
	}
}
