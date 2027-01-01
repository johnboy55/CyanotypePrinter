#pragma once
#include <stdint.h>
struct SimOut { bool set; void operator=(uint32_t bits); };
struct SimIn { operator uint32_t() const; };
struct SimIn1 { struct { operator uint32_t() const; } val; };
struct SimGpio { SimOut out_w1ts{true}, out_w1tc{false}; SimIn in; SimIn1 in1; };
extern SimGpio GPIO;
