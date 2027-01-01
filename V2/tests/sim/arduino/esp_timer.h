#pragma once
#include <stdint.h>
#define ESP_OK 0
struct SimTimer; typedef SimTimer *esp_timer_handle_t;
struct esp_timer_create_args_t { void (*callback)(void *); void *arg; const char *name; };
int esp_timer_create(const esp_timer_create_args_t *, esp_timer_handle_t *);
int esp_timer_start_once(esp_timer_handle_t, uint64_t us);
int esp_timer_stop(esp_timer_handle_t);
