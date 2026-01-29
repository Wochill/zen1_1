/*
 * KS1092 驱动头文件
 * 用于配置和查询 KS1092 双通道 EEG 芯片的增益
 */

#ifndef __KS1092_H
#define __KS1092_H

#include <stdint.h>
#include <stdbool.h>

/* KS1092 寄存器地址 */
#define KS1092_REG_CH1SET    0x00    /* 通道1配置寄存器 */
#define KS1092_REG_CH2SET    0x01    /* 通道2配置寄存器 */

/* 增益值定义（根据数据手册，增益范围 360-2720） */
#define KS1092_GAIN2_360      0x00
#define KS1092_GAIN2_540      0x10
#define KS1092_GAIN2_680      0x02
#define KS1092_GAIN2_720      0x14
#define KS1092_GAIN2_1020     0x12
#define KS1092_GAIN2_1080     0x18
#define KS1092_GAIN2_1360     0x16
#define KS1092_GAIN2_1440     0x1c
#define KS1092_GAIN1_360      0x20
#define KS1092_GAIN1_540      0x30
#define KS1092_GAIN1_680      0x22
#define KS1092_GAIN1_720      0x34
#define KS1092_GAIN1_1020     0x32
#define KS1092_GAIN1_1080     0x38
#define KS1092_GAIN1_1360     0x36
#define KS1092_GAIN1_1440     0x3c

/* 增益值到实际倍数的映射 */
#define KS1092_GAIN_VALUE_360    360
#define KS1092_GAIN_VALUE_540    540
#define KS1092_GAIN_VALUE_680    680
#define KS1092_GAIN_VALUE_720    720
#define KS1092_GAIN_VALUE_1020   1020
#define KS1092_GAIN_VALUE_1080   1080
#define KS1092_GAIN_VALUE_1360   1360
#define KS1092_GAIN_VALUE_1440   1440

/**
 * @brief 初始化 KS1092
 * 
 * @return 0 成功，负数表示失败
 */
int ks1092_init(void);

/**
 * @brief 设置通道增益
 * 
 * @param channel 通道号 (1 或 2)
 * @param gain 增益值 (KS1092_GAIN_xxx)
 * @return 0 成功，负数表示失败
 */
int ks1092_set_gain(uint8_t channel, uint8_t gain);

/**
 * @brief 查询通道增益
 * 
 * @param channel 通道号 (1 或 2)
 * @param gain 输出参数，返回增益值 (KS1092_GAIN_xxx)
 * @return 0 成功，负数表示失败
 */
int ks1092_get_gain(uint8_t channel, uint8_t *gain);

/**
 * @brief 将增益值转换为实际倍数
 * 
 * @param gain 增益值 (KS1092_GAIN_xxx)
 * @return 实际增益倍数
 */
uint16_t ks1092_gain_to_value(uint8_t gain);

/**
 * @brief 将实际倍数转换为增益值
 * 
 * @param value 实际增益倍数
 * @return 增益值 (KS1092_GAIN_xxx)，如果无效返回 0xFF
 */
uint8_t ks1092_value_to_gain(uint16_t value, uint8_t channel);

/**
 * @brief 读取 LDF/FR 引脚状态
 *
 * 板上 FR 与 LDF 通过 0R 互连并接到 MCU，同一引脚读取。
 * 返回 lead_off=true 表示电极脱落（引脚为高）。
 *
 * @param lead_off 输出参数
 * @return 0 成功，负值表示错误
 */
int ks1092_get_ldf(bool *lead_off);

/**
 * @brief 通过 RST 引脚对 KS1092 执行一次硬复位
 *
 * RSTN 为低有效：先拉低一小段时间再拉高，然后等待内部 LDO/逻辑稳定。
 *
 * @return 0 成功，负值表示错误
 */
int ks1092_reset(void);

/**
 * @brief 计算每个 ADC LSB 对应电极端的微伏值（KS1092 + SAADC）
 *
 * 假设：nRF52 SAADC 使用内部参考 0.6V，增益设置 1/4，12-bit 分辨率。
 * 则 ADC 输入满量程 2.4V，LSB = 2.4 / 4096 = 0.00058594 V = 585.94 uV。
 * 电极侧的等效 LSB = 585.94 uV / KS1092_PGA_GAIN。
 *
 * @param gain KS1092 增益寄存器值 (KS1092_GAIN_xxx)
 * @return 每个 ADC LSB 对应的电极端微伏值；无效参数返回负值
 */
float ks1092_adc_lsb_uV(uint8_t gain);

#endif /* __KS1092_H */

