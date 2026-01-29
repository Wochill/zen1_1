#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "led.h"

LOG_MODULE_REGISTER(led, LOG_LEVEL_INF);

/* 从设备树获取 LED3 描述，要求有节点 led3 */
static const struct gpio_dt_spec led3 = GPIO_DT_SPEC_GET(DT_NODELABEL(led3), gpios);

#define LED_STACK_SIZE 512
#define LED_PRIORITY 5
#define LED_PERIOD_MS 500

static void led3_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	if (!device_is_ready(led3.port)) {
		LOG_ERR("LED3 device not ready");
		return;
	}

	if (gpio_pin_configure_dt(&led3, GPIO_OUTPUT_INACTIVE) != 0) {
		LOG_ERR("LED3 config failed");
		return;
	}

	while (1) {
		gpio_pin_toggle_dt(&led3);
		k_msleep(LED_PERIOD_MS);
	}
}

/* 宏静态创建并在系统启动时自动运行 */
K_THREAD_DEFINE(led3_tid, LED_STACK_SIZE, led3_thread,
		NULL, NULL, NULL, LED_PRIORITY, 0, 0);

