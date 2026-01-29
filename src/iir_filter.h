/*
 * Simple IIR filters for EEG: 50 Hz notch + ~100 Hz low-pass
 * Ported from KS108X/KS109X reference.
 */
#ifndef IIR_FILTER_H
#define IIR_FILTER_H

#include <stdint.h>
#include <stdbool.h>

/* 滤波模式定义 */
typedef enum {
	FILTER_MODE_OFF = 0,      /* 关闭滤波 */
	FILTER_MODE_50HZ = 1,     /* 仅50Hz陷波 */
	FILTER_MODE_100HZ = 2,    /* 仅100Hz低通 */
	FILTER_MODE_COMBINED = 3, /* 50Hz+100Hz组合 */
	FILTER_MODE_BANDPASS = 4, /* 0-45Hz 带通 */
	FILTER_MODE_COUNT
} filter_mode_t;

/**
 * @brief 设置通道滤波模式
 * 
 * @param channel 通道号 (0=CH0/通道1, 1=CH1/通道2)
 * @param mode 滤波模式
 * @param enable 是否启用 (false=禁用但保留模式, true=启用)
 * @return 0 成功，负数表示失败
 */
int iir_filter_set_mode(uint8_t channel, filter_mode_t mode, bool enable);

/**
 * @brief 获取通道滤波模式
 * 
 * @param channel 通道号 (0=CH0/通道1, 1=CH1/通道2)
 * @param mode 输出参数，返回当前模式
 * @param enable 输出参数，返回是否启用
 * @return 0 成功，负数表示失败
 */
int iir_filter_get_mode(uint8_t channel, filter_mode_t *mode, bool *enable);

/**
 * @brief 通道1滤波处理
 * 
 * @param x 输入采样值
 * @return 滤波后的采样值（如果滤波禁用则直接返回输入值）
 */
float ks_filter(float x);

/**
 * @brief 通道2滤波处理
 * 
 * @param x 输入采样值
 * @return 滤波后的采样值（如果滤波禁用则直接返回输入值）
 */
float ks_filter1(float x);

/**
 * @brief 重置滤波器状态（清空内部状态变量）
 * 
 * @param channel 通道号 (0=CH0/通道1, 1=CH1/通道2)
 */
void iir_filter_reset(uint8_t channel);

/**
 * @brief 初始化滤波模块（初始化互斥锁）
 * 
 * @return 0 成功
 */
int iir_filter_init(void);

#endif /* IIR_FILTER_H */

