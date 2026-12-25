#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/ledc.h"
#include "esp_monos.h"

volatile int32_t pwm_duty = 128;
volatile int32_t pwm_freq_hz = 1000;
volatile int32_t auto_sweep = 1;

void motor_pwm_task(void *pvParameters) {
    ledc_timer_config_t timer_conf = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = pwm_freq_hz,
        .clk_cfg = LEDC_AUTO_CLK
    };
    ledc_timer_config(&timer_conf);

    ledc_channel_config_t ch_conf = {
        .gpio_num = 2,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = pwm_duty,
        .hpoint = 0
    };
    ledc_channel_config(&ch_conf);

    int dir = 1;
    int32_t last_freq = pwm_freq_hz;
    while (1) {
        if (pwm_freq_hz != last_freq && pwm_freq_hz >= 50 && pwm_freq_hz <= 20000) {
            ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, pwm_freq_hz);
            last_freq = pwm_freq_hz;
            esp_monos_log("INFO", "PWM freq updated to %ld Hz", pwm_freq_hz);
        }
        if (auto_sweep) {
            pwm_duty += dir * 25;
            if (pwm_duty >= 1000) { pwm_duty = 1000; dir = -1; }
            if (pwm_duty <= 20)   { pwm_duty = 20;   dir = 1; }
        }
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, pwm_duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void) {
    esp_monos_start();
    esp_monos_watch_int("pwm_duty", &pwm_duty, true);
    esp_monos_watch_int("pwm_freq_hz", &pwm_freq_hz, true);
    esp_monos_watch_int("auto_sweep", &auto_sweep, true);
    xTaskCreatePinnedToCore(motor_pwm_task, "motor_pwm", 3072, NULL, 4, NULL, 0);
}