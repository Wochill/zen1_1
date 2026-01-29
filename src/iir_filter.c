/*
 * IIR filters ported from KS108X/KS109X reference project.
 * Two cascaded biquads: 50 Hz notch + ~100 Hz low-pass.
 * Single-precision float implementation to reduce CPU cost on nRF52.
 */
#include "iir_filter.h"
#include <string.h>
#include <zephyr/kernel.h>
#include <math.h>

/* 50 Hz 陷波 + ~100 Hz 低通（保留原实现） */
static const float IIR_50HZ_B[3]   = {0.9492331240f, -1.535891458f, 0.9492331240f};
static const float IIR_50HZ_A[3]   = {1.0f, -1.535891458f, 0.8984662480f};
static const float IIR_LPF_B[3]    = {1.0f, 2.0f, 1.0f};
static const float IIR_LPF_A[3]    = {1.0f, -0.453119521f, 0.466325571f};
static const float IIR_LPF_GAIN    = 0.2533015125f;
static const float IIR_LPF_B1[3]   = {1.0f, 2.0f, 1.0f};
static const float IIR_LPF_A1[3]   = {1.0f, -0.328975677f, 0.064587655f};
static const float IIR_LPF_GAIN1   = 0.1839029944f;

/* 0-45 Hz 带通（Fs=500Hz, 4阶Butterworth，双二阶） */
static const float IIR_BPF45_B[3] = {0.056455727f, 0.112911455f, 0.056455727f};
static const float IIR_BPF45_A[3] = {1.0f, -1.22485948f, 0.45032698f};

/* State for channel 0 */
static float w2, w3;
static float l2, l3;
static float L2, L3;
static float bp2, bp3;

/* State for channel 1 */
static float w22, w33;
static float l22, l33;
static float L22, L33;
static float bp22, bp33;

/* 滤波模式配置（通道0和通道1独立） */
typedef struct {
	filter_mode_t mode;
	bool enabled;
} filter_config_t;

static filter_config_t filter_config[2] = {
	{FILTER_MODE_COMBINED, true},  /* 通道0默认：组合滤波启用 */
	{FILTER_MODE_COMBINED, true},  /* 通道1默认：组合滤波启用 */
};

/* 互斥锁保护滤波配置的访问 */
static struct k_mutex filter_config_mutex;


static float IIR_50HZ(float x)
{
	float w = x - IIR_50HZ_A[1] * w2 - IIR_50HZ_A[2] * w3;
	float y = IIR_50HZ_B[0] * w + IIR_50HZ_B[1] * w2 + IIR_50HZ_B[2] * w3;
	w3 = w2;
	w2 = w;
	return y;
}

static float IIR_100HZ_LPF(float x)
{
	float w = x - IIR_LPF_A[1] * l2 - IIR_LPF_A[2] * l3;
	float y = (IIR_LPF_B[0] * w + IIR_LPF_B[1] * l2 + IIR_LPF_B[2] * l3) * IIR_LPF_GAIN;
	l3 = l2;
	l2 = w;

	float w2p = y - IIR_LPF_A1[1] * L2 - IIR_LPF_A1[2] * L3;
	float y2 = (IIR_LPF_B1[0] * w2p + IIR_LPF_B1[1] * L2 + IIR_LPF_B1[2] * L3) * IIR_LPF_GAIN1;
	L3 = L2;
	L2 = w2p;
	return y2;
}

static float IIR1_50HZ(float x)
{
	float w = x - IIR_50HZ_A[1] * w22 - IIR_50HZ_A[2] * w33;
	float y = IIR_50HZ_B[0] * w + IIR_50HZ_B[1] * w22 + IIR_50HZ_B[2] * w33;
	w33 = w22;
	w22 = w;
	return y;
}

static float IIR1_100HZ_LPF(float x)
{
	float w = x - IIR_LPF_A[1] * l22 - IIR_LPF_A[2] * l33;
	float y = (IIR_LPF_B[0] * w + IIR_LPF_B[1] * l22 + IIR_LPF_B[2] * l33) * IIR_LPF_GAIN;
	l33 = l22;
	l22 = w;

	float w2p = y - IIR_LPF_A1[1] * L22 - IIR_LPF_A1[2] * L33;
	float y2 = (IIR_LPF_B1[0] * w2p + IIR_LPF_B1[1] * L22 + IIR_LPF_B1[2] * L33) * IIR_LPF_GAIN1;
	L33 = L22;
	L22 = w2p;
	return y2;
}

/* 0-45Hz 带通 - 通道0 */
static float IIR_45HZ_BPF(float x)
{
	float w = x - IIR_BPF45_A[1] * bp2 - IIR_BPF45_A[2] * bp3;
	float y = IIR_BPF45_B[0] * w + IIR_BPF45_B[1] * bp2 + IIR_BPF45_B[2] * bp3;
	bp3 = bp2;
	bp2 = w;
	return y;
}

/* 0-45Hz 带通 - 通道1 */
static float IIR1_45HZ_BPF(float x)
{
	float w = x - IIR_BPF45_A[1] * bp22 - IIR_BPF45_A[2] * bp33;
	float y = IIR_BPF45_B[0] * w + IIR_BPF45_B[1] * bp22 + IIR_BPF45_B[2] * bp33;
	bp33 = bp22;
	bp22 = w;
	return y;
}

/* 通道0滤波处理（根据配置的模式） */
float ks_filter(float x)
{
	filter_config_t cfg;
	int ret;
	
	/* 加锁读取配置（快速读取，最小化锁持有时间） */
	/* 使用K_NO_WAIT避免阻塞实时采样，如果获取失败则使用默认配置 */
	ret = k_mutex_lock(&filter_config_mutex, K_NO_WAIT);
	if (ret == 0) {
		cfg = filter_config[0];
		k_mutex_unlock(&filter_config_mutex);
	} else {
		/* 锁获取失败（罕见情况），使用默认配置继续处理 */
		cfg.mode = FILTER_MODE_COMBINED;
		cfg.enabled = true;
	}
	
	if (!cfg.enabled || cfg.mode == FILTER_MODE_OFF) {
		return x;  /* 滤波禁用，直接返回 */
	}
	
	switch (cfg.mode) {
	case FILTER_MODE_50HZ:
		return IIR_50HZ(x);
	case FILTER_MODE_100HZ:
		return IIR_100HZ_LPF(x);
	case FILTER_MODE_COMBINED:
		return IIR_100HZ_LPF(IIR_50HZ(x));
	case FILTER_MODE_BANDPASS:
		return IIR_45HZ_BPF(x);
	default:
		return x;
	}
}

/* 通道1滤波处理（根据配置的模式） */
float ks_filter1(float x)
{
	filter_config_t cfg;
	int ret;
	
	/* 加锁读取配置（快速读取，最小化锁持有时间） */
	/* 使用K_NO_WAIT避免阻塞实时采样，如果获取失败则使用默认配置 */
	ret = k_mutex_lock(&filter_config_mutex, K_NO_WAIT);
	if (ret == 0) {
		cfg = filter_config[1];
		k_mutex_unlock(&filter_config_mutex);
	} else {
		/* 锁获取失败（罕见情况），使用默认配置继续处理 */
		cfg.mode = FILTER_MODE_COMBINED;
		cfg.enabled = true;
	}
	
	if (!cfg.enabled || cfg.mode == FILTER_MODE_OFF) {
		return x;  /* 滤波禁用，直接返回 */
	}
	
	switch (cfg.mode) {
	case FILTER_MODE_50HZ:
		return IIR1_50HZ(x);
	case FILTER_MODE_100HZ:
		return IIR1_100HZ_LPF(x);
	case FILTER_MODE_COMBINED:
		return IIR1_100HZ_LPF(IIR1_50HZ(x));
	case FILTER_MODE_BANDPASS:
		return IIR1_45HZ_BPF(x);
	default:
		return x;
	}
}

/* 滤波控制函数实现 */
int iir_filter_set_mode(uint8_t channel, filter_mode_t mode, bool enable)
{
	if (channel >= 2) {
		return -1;  /* 无效通道 */
	}
	
	if (mode >= FILTER_MODE_COUNT) {
		return -2;  /* 无效模式 */
	}
	
	/* 加锁修改配置 */
	k_mutex_lock(&filter_config_mutex, K_FOREVER);
	filter_config[channel].mode = mode;
	filter_config[channel].enabled = enable;
	k_mutex_unlock(&filter_config_mutex);
	
	return 0;
}

int iir_filter_get_mode(uint8_t channel, filter_mode_t *mode, bool *enable)
{
	if (channel >= 2) {
		return -1;  /* 无效通道 */
	}
	
	/* 加锁读取配置 */
	k_mutex_lock(&filter_config_mutex, K_FOREVER);
	if (mode) {
		*mode = filter_config[channel].mode;
	}
	if (enable) {
		*enable = filter_config[channel].enabled;
	}
	k_mutex_unlock(&filter_config_mutex);
	
	return 0;
}

void iir_filter_reset(uint8_t channel)
{
	/* 重置操作不需要加锁，因为只操作状态变量，不涉及配置 */
	if (channel == 0) {
		/* 重置通道0的状态变量 */
		w2 = w3 = 0.0f;
		l2 = l3 = 0.0f;
		L2 = L3 = 0.0f;
		bp2 = bp3 = 0.0f;
	} else if (channel == 1) {
		/* 重置通道1的状态变量 */
		w22 = w33 = 0.0f;
		l22 = l33 = 0.0f;
		L22 = L33 = 0.0f;
		bp22 = bp33 = 0.0f;
	}
}

/**
 * @brief 初始化滤波模块（初始化互斥锁）
 * 
 * @return 0 成功
 */
int iir_filter_init(void)
{
	k_mutex_init(&filter_config_mutex);
	return 0;
}

