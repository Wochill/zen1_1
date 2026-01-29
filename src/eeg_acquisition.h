/*
 * EEG Acquisition Module
 * 封装 ADC 采样、定时器、工作队列等数据采集逻辑
 */

#ifndef __EEG_ACQUISITION_H
#define __EEG_ACQUISITION_H

#include <stdint.h>
#include <stdbool.h>

/* 采样数据结构 */
struct eeg_sample {
	int16_t ch0;        /* 通道0 ADC值 */
	int16_t ch1;        /* 通道1 ADC值 */
	uint32_t timestamp; /* 采样时间戳（cycles） */
};

/* 采样数据回调函数类型 */
typedef void (*eeg_sample_cb_t)(const struct eeg_sample *sample, void *user_data);

/* 统计信息结构 */
struct eeg_stats {
	uint32_t total_samples;   /* 总采样数 */
	uint32_t ready_samples;   /* 就绪采样数 */
	uint32_t buffer_used;     /* 缓冲区使用量 */
	uint32_t buffer_size;     /* 缓冲区总大小 */
	uint32_t overflow_count;  /* 溢出次数 */
};

/**
 * @brief 初始化 EEG 采集模块
 * 
 * @param sample_rate_hz 采样频率（Hz），例如 500
 * @param buffer_depth 环形缓冲区深度，例如 1024
 * @return 0 成功，负数表示失败
 */
int eeg_acquisition_init(uint32_t sample_rate_hz, uint32_t buffer_depth);

/**
 * @brief 启动 EEG 数据采集
 * 
 * @param callback 采样数据回调函数（可为 NULL，表示不使用回调）
 * @param user_data 回调函数的用户数据指针
 * @return 0 成功，负数表示失败
 */
int eeg_acquisition_start(eeg_sample_cb_t callback, void *user_data);

/**
 * @brief 停止 EEG 数据采集
 */
void eeg_acquisition_stop(void);

/**
 * @brief 从缓冲区读取一个采样（非阻塞）
 * 
 * @param sample 输出参数，存储读取的采样数据
 * @return true 成功读取，false 缓冲区为空
 */
bool eeg_acquisition_read_sample(struct eeg_sample *sample);

/**
 * @brief 获取就绪采样数量
 * 
 * @return 就绪采样数量
 */
uint32_t eeg_acquisition_get_ready_count(void);

/**
 * @brief 获取统计信息
 * 
 * @param stats 输出参数，存储统计信息
 */
void eeg_acquisition_get_stats(struct eeg_stats *stats);

/**
 * @brief 清空缓冲区
 */
void eeg_acquisition_clear_buffer(void);

#endif /* __EEG_ACQUISITION_H */

