/*
 * KS1092 驱动实现
 * 适配 Zephyr RTOS，使用 Zephyr SPI API
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "ks1092.h"

LOG_MODULE_REGISTER(ks1092, LOG_LEVEL_DBG);

/* SPI 设备树节点标签 */
#define KS1092_SPI_NODE DT_NODELABEL(spi1)

/* 检查 SPI 设备是否可用 */
#if !DT_NODE_EXISTS(KS1092_SPI_NODE)
#error "SPI1 device not found in device tree"
#endif

/* CS 引脚定义（GPIO 15） */
#define KS1092_CS_NODE DT_NODELABEL(gpio0)
#define KS1092_CS_PIN  15
/* RSTN 引脚（低有效），GPIO19 */
#define KS1092_RST_NODE DT_NODELABEL(gpio0)
#define KS1092_RST_PIN  19
/* EN 引脚（高有效），GPIO20：使能 KS1092 供电/工作 */
#define KS1092_EN_NODE  DT_NODELABEL(gpio0)
#define KS1092_EN_PIN   20
/* LDF/FR 脱落检测引脚（高表示脱落），GPIO23。
 * 板上 FR 与 LDF 通过 0R 互连，并连到 MCU P0.23。
 * 设为纯输入，避免 MCU 上拉影响芯片侧电平。
 */
#define KS1092_LDF_NODE DT_NODELABEL(gpio0)
#define KS1092_LDF_PIN  23

/* SPI 设备 */
static const struct device *spi_dev = DEVICE_DT_GET(KS1092_SPI_NODE);

/* CS GPIO 设备 */
static const struct device *cs_gpio_dev = DEVICE_DT_GET(KS1092_CS_NODE);
/* RST GPIO 设备 */
static const struct device *rst_gpio_dev = DEVICE_DT_GET(KS1092_RST_NODE);
/* EN GPIO 设备 */
static const struct device *en_gpio_dev  = DEVICE_DT_GET(KS1092_EN_NODE);
/* LDF GPIO 设备 */
static const struct device *ldf_gpio_dev = DEVICE_DT_GET(KS1092_LDF_NODE);

/* SPI 配置 */
static const struct spi_config spi_cfg = {
	/* KS1092 要求 SPI Mode 1（CPOL=0, CPHA=1） */
	.operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA,
	.frequency = 500000,  /* 500 kHz，确保低速连续时钟 */
	.slave = 0,
};

/* SPI 缓冲区 */
static uint8_t tx_buf[3];
static uint8_t rx_buf[3];

/* 校验增益值是否在支持列表 */
static bool ks1092_is_valid_gain(uint8_t channel, uint8_t gain)
{
	switch (channel) {
	case 1:
		return gain == KS1092_GAIN1_360  || gain == KS1092_GAIN1_540  ||
		       gain == KS1092_GAIN1_680  || gain == KS1092_GAIN1_720  ||
		       gain == KS1092_GAIN1_1020 || gain == KS1092_GAIN1_1080 ||
		       gain == KS1092_GAIN1_1360 || gain == KS1092_GAIN1_1440;
	case 2:
		return gain == KS1092_GAIN2_360  || gain == KS1092_GAIN2_540  ||
		       gain == KS1092_GAIN2_680  || gain == KS1092_GAIN2_720  ||
		       gain == KS1092_GAIN2_1020 || gain == KS1092_GAIN2_1080 ||
		       gain == KS1092_GAIN2_1360 || gain == KS1092_GAIN2_1440;
	default:
		return false;
	}
}

/**
 * @brief CS 引脚控制
 */
static inline void cs_low(void)
{
	gpio_pin_set_raw(cs_gpio_dev, KS1092_CS_PIN, 0);
}

static inline void cs_high(void)
{
	gpio_pin_set_raw(cs_gpio_dev, KS1092_CS_PIN, 1);
}

/**
 * @brief 写寄存器
 */
static int ks1092_write_reg(uint8_t reg_addr, uint8_t data)
{
	struct spi_buf tx_bufs[] = {
		{
			.buf = tx_buf,
			.len = 3,
		},
	};
	struct spi_buf_set tx = {
		.buffers = tx_bufs,
		.count = 1,
	};

	tx_buf[0] = 0x20 | reg_addr;  /* 写命令：0x20 | 寄存器地址 */
	tx_buf[1] = 0x00;             /* 寄存器数量 */
	tx_buf[2] = data;             /* 要写入的数据 */
	cs_low();
	k_msleep(10);
	int ret = spi_write(spi_dev, &spi_cfg, &tx);
	k_msleep(10);
	cs_high();

	if (ret != 0) {
		LOG_ERR("SPI write failed: %d", ret);
		return ret;
	}

	return 0;
}

/**
 * @brief 读寄存器
 */
static int ks1092_read_reg(uint8_t reg_addr, uint8_t *data)
{
	struct spi_buf tx_bufs[] = {
		{
			.buf = tx_buf,
			.len = 3,
		},
	};
	struct spi_buf rx_bufs[] = {
		{
			.buf = rx_buf,
			.len = 3,
		},
	};
	struct spi_buf_set tx = {
		.buffers = tx_bufs,
		.count = 1,
	};
	struct spi_buf_set rx = {
		.buffers = rx_bufs,
		.count = 1,
	};

	tx_buf[0] = 0x10 | reg_addr;  /* 读命令：0x10 | 寄存器地址 */
	tx_buf[1] = 0x00;              /* 寄存器数量 */
	tx_buf[2] = 0xFF;              /*  dummy 字节 */

	cs_low();
	k_msleep(10);
	int ret = spi_transceive(spi_dev, &spi_cfg, &tx, &rx);
	k_msleep(10);
	cs_high();

	if (ret != 0) {
		LOG_ERR("SPI read failed: %d", ret);
		return ret;
	}

	*data = rx_buf[2];  /* 返回第三个字节 */
	return 0;
}

/**
 * @brief 初始化 KS1092
 */
int ks1092_init(void)
{
	/* 检查 SPI 设备是否就绪 */
	if (!device_is_ready(spi_dev)) {
		LOG_ERR("SPI device not ready");
		return -ENODEV;
	}

	/* 配置 CS 引脚 */
	if (!device_is_ready(cs_gpio_dev)) {
		LOG_ERR("GPIO device not ready");
		return -ENODEV;
	}

	int ret = gpio_pin_configure(cs_gpio_dev, KS1092_CS_PIN, GPIO_OUTPUT_INACTIVE);
	if (ret != 0) {
		LOG_ERR("Failed to configure CS pin: %d", ret);
		return ret;
	}

	cs_high();  /* 初始状态 CS 为高 */
	k_msleep(10);

	/* 配置 RSTN 引脚：低有效，上电后保持高电平 */
	if (!device_is_ready(rst_gpio_dev)) {
		LOG_ERR("RST GPIO device not ready");
		return -ENODEV;
	}
	ret = gpio_pin_configure(rst_gpio_dev, KS1092_RST_PIN, GPIO_OUTPUT_HIGH);
	if (ret != 0) {
		LOG_ERR("Failed to configure RST pin: %d", ret);
		return ret;
	}

	/* 配置 EN 引脚：高有效，上电时拉高以使能 KS1092 */
	if (!device_is_ready(en_gpio_dev)) {
		LOG_ERR("EN GPIO device not ready");
		return -ENODEV;
	}
	ret = gpio_pin_configure(en_gpio_dev, KS1092_EN_PIN, GPIO_OUTPUT_HIGH);
	if (ret != 0) {
		LOG_ERR("Failed to configure EN pin: %d", ret);
		return ret;
	}

	/* LDF 引脚为芯片输出，高表示脱落，这里配置为输入上拉 */
	if (!device_is_ready(ldf_gpio_dev)) {
		LOG_ERR("LDF GPIO device not ready");
		return -ENODEV;
	}
	ret = gpio_pin_configure(ldf_gpio_dev, KS1092_LDF_PIN, GPIO_INPUT);
	if (ret != 0) {
		LOG_ERR("Failed to configure LDF pin: %d", ret);
		return ret;
	}

	LOG_INF("KS1092 initialized");
	return 0;
}

int ks1092_reset(void)
{
	/* 通过 RST 引脚对 KS1092 执行一次硬复位 */
	if (!device_is_ready(rst_gpio_dev)) {
		LOG_ERR("RST GPIO device not ready");
		return -ENODEV;
	}

	/* 确保 EN 已经拉高（设备处于上电状态） */
	if (!device_is_ready(en_gpio_dev)) {
		LOG_ERR("EN GPIO device not ready");
		return -ENODEV;
	}

	LOG_INF("Resetting KS1092 via RST pin");
	gpio_pin_set_raw(rst_gpio_dev, KS1092_RST_PIN, 0);
	k_msleep(1);
	gpio_pin_set_raw(rst_gpio_dev, KS1092_RST_PIN, 1);

	/* 复位后等待内部 LDO/电平稳定再访问 SPI，满足手册时序要求 */
	k_msleep(2);

	return 0;
}

int ks1092_get_ldf(bool *lead_off)
{
	if (lead_off == NULL) {
		return -EINVAL;
	}
	int val = gpio_pin_get(ldf_gpio_dev, KS1092_LDF_PIN);
	if (val < 0) {
		return val;
	}
	/* LDF/FR 高表示脱落，低表示连接正常 */
	*lead_off = (val != 0);
	return 0;
}

/**
 * @brief 设置通道增益
 */
int ks1092_set_gain(uint8_t channel, uint8_t gain)
{
	if (channel < 1 || channel > 2) {
		LOG_ERR("Invalid channel: %d", channel);
		return -EINVAL;
	}

	if (!ks1092_is_valid_gain(channel, gain)) {
		LOG_ERR("Invalid gain 0x%02x for channel %d", gain, channel);
		return -EINVAL;
	}

	uint8_t reg_addr = (channel == 1) ? KS1092_REG_CH1SET : KS1092_REG_CH2SET;

	/* 直接写入完整增益配置 */
	int ret = ks1092_write_reg(reg_addr, gain);
	if (ret != 0) {
		return ret;
	}

	LOG_INF("Channel %d gain set to 0x%02x", channel, gain);
	return 0;
}

/**
 * @brief 查询通道增益
 */
int ks1092_get_gain(uint8_t channel, uint8_t *gain)
{
	if (channel < 1 || channel > 2) {
		LOG_ERR("Invalid channel: %d", channel);
		return -EINVAL;
	}

	if (gain == NULL) {
		return -EINVAL;
	}

	uint8_t reg_addr = (channel == 1) ? KS1092_REG_CH1SET : KS1092_REG_CH2SET;
	
	uint8_t reg_value;
	int ret = ks1092_read_reg(reg_addr, &reg_value);
	if (ret != 0) {
		return ret;
	}

	*gain = reg_value;

	return 0;
}

/**
 * @brief 将增益值转换为实际倍数
 */
uint16_t ks1092_gain_to_value(uint8_t gain)
{
	switch (gain) {
	case KS1092_GAIN1_360:
	case KS1092_GAIN2_360:
		return KS1092_GAIN_VALUE_360;
	case KS1092_GAIN1_540:
	case KS1092_GAIN2_540:
		return KS1092_GAIN_VALUE_540;
	case KS1092_GAIN1_680:
	case KS1092_GAIN2_680:
		return KS1092_GAIN_VALUE_680;
	case KS1092_GAIN1_720:
	case KS1092_GAIN2_720:
		return KS1092_GAIN_VALUE_720;
	case KS1092_GAIN1_1020:
	case KS1092_GAIN2_1020:
		return KS1092_GAIN_VALUE_1020;
	case KS1092_GAIN1_1080:
	case KS1092_GAIN2_1080:
		return KS1092_GAIN_VALUE_1080;
	case KS1092_GAIN1_1360:
	case KS1092_GAIN2_1360:
		return KS1092_GAIN_VALUE_1360;
	case KS1092_GAIN1_1440:
	case KS1092_GAIN2_1440:
		return KS1092_GAIN_VALUE_1440;
	default:
		return 0;
	}
}

/**
 * @brief 将实际倍数转换为增益值
 */
uint8_t ks1092_value_to_gain(uint16_t value, uint8_t channel)
{
	if (channel == 1) {
		if (value <= 360) {
			return KS1092_GAIN1_360;
		} else if (value <= 540) {
			return KS1092_GAIN1_540;
		} else if (value <= 680) {
			return KS1092_GAIN1_680;
		} else if (value <= 720) {
			return KS1092_GAIN1_720;
		} else if (value <= 1020) {
			return KS1092_GAIN1_1020;
		} else if (value <= 1080) {
			return KS1092_GAIN1_1080;
		} else if (value <= 1360) {
			return KS1092_GAIN1_1360;
		} else if (value <= 1440) {
			return KS1092_GAIN1_1440;
		} else {
			return 0xFF;
		}
	} else if (channel == 2) {
		if (value <= 360) {
			return KS1092_GAIN2_360;
		} else if (value <= 540) {
			return KS1092_GAIN2_540;
		} else if (value <= 680) {
			return KS1092_GAIN2_680;
		} else if (value <= 720) {
			return KS1092_GAIN2_720;
		} else if (value <= 1020) {
			return KS1092_GAIN2_1020;
		} else if (value <= 1080) {
			return KS1092_GAIN2_1080;
		} else if (value <= 1360) {
			return KS1092_GAIN2_1360;
		} else if (value <= 1440) {
			return KS1092_GAIN2_1440;
		} else {
			return 0xFF;
		}
	} else {
		return 0xFF;
	}
}

float ks1092_adc_lsb_uV(uint8_t gain)
{
	uint16_t pga_gain = ks1092_gain_to_value(gain);
	if (pga_gain == 0) {
		return -1.0f;
	}

	/* nRF52 SAADC: Vref=0.6V, gain=1/4 => FS=2.4V; 12-bit => LSB=585.94 uV */
	const float adc_lsb_uV = 2400000.0f / 4096.0f; /* 2.4V -> uV */
	return adc_lsb_uV / (float)pga_gain;
}

