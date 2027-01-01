#pragma once
#include <stdint.h>
#define ESP_OK 0
enum { GPTIMER_CLK_SRC_DEFAULT, GPTIMER_COUNT_UP };
struct gptimer_t; typedef gptimer_t *gptimer_handle_t;
struct gptimer_config_t { int clk_src, direction; uint32_t resolution_hz; int intr_priority; };
struct gptimer_alarm_event_data_t { uint64_t count_value, alarm_value; };
struct gptimer_alarm_config_t { uint64_t alarm_count, reload_count; };
struct gptimer_event_callbacks_t { bool (*on_alarm)(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *); };
int gptimer_new_timer(const gptimer_config_t *, gptimer_handle_t *);
int gptimer_register_event_callbacks(gptimer_handle_t, const gptimer_event_callbacks_t *, void *);
int gptimer_enable(gptimer_handle_t); int gptimer_start(gptimer_handle_t); int gptimer_stop(gptimer_handle_t);
int gptimer_set_raw_count(gptimer_handle_t, uint64_t); int gptimer_set_alarm_action(gptimer_handle_t, const gptimer_alarm_config_t *);
