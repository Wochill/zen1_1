/*
 * EEG Acquisition Module Implementation
 * 实现 ADC 采样、定时器、工作队列等数据采集逻辑
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <hal/nrf_saadc.h>
#include "eeg_acquisition.h"

/* ADC 设备句柄 */
static const struct device *adc_dev = DEVICE_DT_GET(DT_NODELABEL(adc));

/* 通道索引定义 */
#define ADC_CH0 0  /* AIN0 (P0.02) */
#define ADC_CH1 1  /* AIN2 (P0.04) */

/* 模块状态 */
static bool module_initialized = false;
static bool module_running = false;

/* 采样配置 */
static uint32_t sample_rate_hz = 500;
static uint32_t sample_period_ms = 2;
static uint32_t buffer_depth = 1024;

/* 采样数据结构 - 使用静态分配，最大支持 2048 个样本 */
#define MAX_BUFFER_DEPTH 2048
static struct eeg_sample sample_buf_static[MAX_BUFFER_DEPTH];
static struct eeg_sample *sample_buf = NULL;
static volatile size_t write_pos = 0;   /* 写入位置（采样线程） */
static volatile size_t read_pos = 0;    /* 读取位置（处理线程） */
static atomic_t samples_ready = ATOMIC_INIT(0);  /* 就绪采样数量 */
static atomic_t sample_count = ATOMIC_INIT(0);    /* 总采样计数 */
static atomic_t overflow_count = ATOMIC_INIT(0);  /* 溢出计数 */

/* 回调函数 */
static eeg_sample_cb_t sample_callback = NULL;
static void *callback_user_data = NULL;

/* 调试：ADC 采样与缓冲写入耗时统计 */
#define EEG_DEBUG_TIMING 1
#if EEG_DEBUG_TIMING
static uint32_t adc_last_ts_ms;
static uint32_t adc_interval_max_ms;
static uint32_t adc_read_time_max_ms;
static uint32_t adc_batch_count;
static uint32_t adc_stats_last_print_ms;
#endif

/* 定时器和工作队列 */
static struct k_timer sample_timer;
static struct k_work adc_work;
static struct k_work_q adc_work_queue;
static K_THREAD_STACK_DEFINE(adc_work_stack, 1024);

/* ADC 配置 */
static int adc_configure(void)
{
	int ret;

	if (!device_is_ready(adc_dev)) {
		printk("ADC device not ready\n");
		return -ENODEV;
	}

	/* 配置通道0：使用较短的采集时间以支持高速采样 */
	struct adc_channel_cfg ch_cfg = {
		.gain = ADC_GAIN_1_4,
		.reference = ADC_REF_INTERNAL,
		.acquisition_time = ADC_ACQ_TIME(ADC_ACQ_TIME_MICROSECONDS, 3), /* 3us采集时间 */
		.channel_id = ADC_CH0,
		.differential = 0,
		.input_positive = NRF_SAADC_INPUT_AIN0,
	};
	ret = adc_channel_setup(adc_dev, &ch_cfg);
	if (ret != 0) {
		printk("ADC ch0 setup failed: %d\n", ret);
		return ret;
	}

	/* 配置通道1 */
	ch_cfg.channel_id = ADC_CH1;
	ch_cfg.input_positive = NRF_SAADC_INPUT_AIN2;
	ret = adc_channel_setup(adc_dev, &ch_cfg);
	if (ret != 0) {
		printk("ADC ch1 setup failed: %d\n", ret);
		return ret;
	}

	return 0;
}

/* ADC采样工作函数：在工作队列中执行，避免阻塞定时器中断 */
static void adc_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	
	if (!module_running || sample_buf == NULL) {
		return;
	}

#if EEG_DEBUG_TIMING
	uint32_t t_start = k_uptime_get_32();
	if (adc_last_ts_ms != 0U) {
		uint32_t interval = t_start - adc_last_ts_ms;
		if (interval > adc_interval_max_ms) {
			adc_interval_max_ms = interval;
		}
	}
	adc_last_ts_ms = t_start;
#endif

	int16_t raw[2] = {0};
	const struct adc_sequence sequence = {
		.channels = BIT(ADC_CH0) | BIT(ADC_CH1),
		.buffer = raw,
		.buffer_size = sizeof(raw),
		.resolution = 12,
	};

	int ret = adc_read(adc_dev, &sequence);
	if (ret != 0) {
		printk("adc_read failed: %d\n", ret);
		return;
	}

	/* 将采样数据写入环形缓冲区 */
	size_t next_pos = (write_pos + 1) % buffer_depth;
	
	/* 检查缓冲区是否已满（避免覆盖未处理的数据） */
	if (next_pos != read_pos) {
		sample_buf[write_pos].ch0 = raw[0];
		sample_buf[write_pos].ch1 = raw[1];
		sample_buf[write_pos].timestamp = k_cycle_get_32();
		write_pos = next_pos;
		
		atomic_inc(&sample_count);
		atomic_inc(&samples_ready);
		
		/* 如果设置了回调，立即调用 */
		if (sample_callback != NULL) {
			sample_callback(&sample_buf[(write_pos - 1 + buffer_depth) % buffer_depth],
				       callback_user_data);
		}
	} else {
		/* 缓冲区满，丢弃采样 */
		atomic_inc(&overflow_count);
		printk("WARNING: Buffer overflow!\n");
	}

#if EEG_DEBUG_TIMING
	uint32_t t_end = k_uptime_get_32();
	uint32_t dt = t_end - t_start;
	if (dt > adc_read_time_max_ms) {
		adc_read_time_max_ms = dt;
	}
	adc_batch_count++;

	if ((t_end - adc_stats_last_print_ms) >= 1000U) {
		printk("[ADC] interval_max=%u ms read_max=%u ms batches=%u\n",
		       adc_interval_max_ms, adc_read_time_max_ms, adc_batch_count);
		adc_interval_max_ms = 0U;
		adc_read_time_max_ms = 0U;
		adc_batch_count = 0U;
		adc_stats_last_print_ms = t_end;
	}
#endif
}

/* 定时器到期回调：触发ADC采样 */
static void sample_timer_handler(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	if (module_running) {
		/* 提交ADC采样工作到工作队列 */
		k_work_submit_to_queue(&adc_work_queue, &adc_work);
	}
}

int eeg_acquisition_init(uint32_t sample_rate_hz_param, uint32_t buffer_depth_param)
{
	if (module_initialized) {
		printk("EEG acquisition already initialized\n");
		return -EALREADY;
	}

	/* 参数验证 */
	if (sample_rate_hz_param == 0 || sample_rate_hz_param > 10000) {
		printk("Invalid sample rate: %u Hz\n", sample_rate_hz_param);
		return -EINVAL;
	}

	if (buffer_depth_param == 0 || buffer_depth_param > MAX_BUFFER_DEPTH) {
		printk("Invalid buffer depth: %u (max %d)\n", buffer_depth_param, MAX_BUFFER_DEPTH);
		return -EINVAL;
	}

	sample_rate_hz = sample_rate_hz_param;
	sample_period_ms = 1000 / sample_rate_hz;
	buffer_depth = buffer_depth_param;

	/* 使用静态分配的缓冲区 */
	sample_buf = sample_buf_static;

	/* 初始化 ADC */
	int ret = adc_configure();
	if (ret != 0) {
		sample_buf = NULL;
		return ret;
	}

	/* 初始化工作队列 */
	k_work_queue_init(&adc_work_queue);
	k_work_queue_start(&adc_work_queue, adc_work_stack,
			   K_THREAD_STACK_SIZEOF(adc_work_stack),
			   K_PRIO_PREEMPT(5), NULL);
	
	/* 初始化ADC工作项 */
	k_work_init(&adc_work, adc_work_handler);
	
	/* 初始化定时器 */
	k_timer_init(&sample_timer, sample_timer_handler, NULL);

	/* 重置状态 */
	write_pos = 0;
	read_pos = 0;
	atomic_set(&samples_ready, 0);
	atomic_set(&sample_count, 0);
	atomic_set(&overflow_count, 0);

	module_initialized = true;
	printk("EEG acquisition initialized: %u Hz, buffer=%u\n",
	       sample_rate_hz, buffer_depth);

	return 0;
}

int eeg_acquisition_start(eeg_sample_cb_t callback, void *user_data)
{
	if (!module_initialized) {
		printk("EEG acquisition not initialized\n");
		return -ENOTSUP;
	}

	if (module_running) {
		printk("EEG acquisition already running\n");
		return -EALREADY;
	}

	sample_callback = callback;
	callback_user_data = user_data;

	/* 启动定时器 */
	k_timer_start(&sample_timer, K_MSEC(sample_period_ms), 
		      K_MSEC(sample_period_ms));

	module_running = true;
	printk("EEG acquisition started at %u Hz\n", sample_rate_hz);

	return 0;
}

void eeg_acquisition_stop(void)
{
	if (!module_running) {
		return;
	}

	/* 停止定时器 */
	k_timer_stop(&sample_timer);

	module_running = false;
	sample_callback = NULL;
	callback_user_data = NULL;

	printk("EEG acquisition stopped\n");
}

bool eeg_acquisition_read_sample(struct eeg_sample *sample)
{
	if (sample == NULL || sample_buf == NULL) {
		return false;
	}

	if (read_pos == write_pos) {
		/* 缓冲区空 */
		return false;
	}

	/* 读取一个采样 */
	*sample = sample_buf[read_pos];
	read_pos = (read_pos + 1) % buffer_depth;
	atomic_dec(&samples_ready);

	return true;
}

uint32_t eeg_acquisition_get_ready_count(void)
{
	return atomic_get(&samples_ready);
}

void eeg_acquisition_get_stats(struct eeg_stats *stats)
{
	if (stats == NULL) {
		return;
	}

	stats->total_samples = atomic_get(&sample_count);
	stats->ready_samples = atomic_get(&samples_ready);
	stats->overflow_count = atomic_get(&overflow_count);
	stats->buffer_size = buffer_depth;

	/* 计算缓冲区使用量 */
	if (write_pos >= read_pos) {
		stats->buffer_used = write_pos - read_pos;
	} else {
		stats->buffer_used = buffer_depth - read_pos + write_pos;
	}
}

void eeg_acquisition_clear_buffer(void)
{
	read_pos = write_pos;
	atomic_set(&samples_ready, 0);
}

