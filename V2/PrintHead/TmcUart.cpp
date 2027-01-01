#include "TmcUart.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "esp_idf_version.h"

static const uart_port_t PORT = UART_NUM_1;

uint8_t TmcUart::crc(const uint8_t *d, int n) {          // CRC8, poly 0x07, LSB-first per TMC datasheet
  uint8_t c = 0;
  for (int i = 0; i < n; i++) {
    uint8_t b = d[i];
    for (int j = 0; j < 8; j++) {
      if ((c >> 7) ^ (b & 1)) c = (uint8_t)((c << 1) ^ 0x07);
      else c = (uint8_t)(c << 1);
      b >>= 1;
    }
  }
  return c;
}

bool TmcUart::begin(int pin, uint32_t baud) {
  uart_config_t cfg = {};
  cfg.baud_rate = (int)baud;
  cfg.data_bits = UART_DATA_8_BITS;
  cfg.parity = UART_PARITY_DISABLE;
  cfg.stop_bits = UART_STOP_BITS_1;
  cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
#if ESP_IDF_VERSION_MAJOR >= 5
  cfg.source_clk = UART_SCLK_DEFAULT;
#else
  cfg.source_clk = UART_SCLK_APB;
#endif
  if (!uart_is_driver_installed(PORT) && uart_driver_install(PORT, 256, 0, 0, nullptr, 0) != ESP_OK) return false;
  if (uart_param_config(PORT, &cfg) != ESP_OK) return false;
  // One pin for both directions: open-drain output with pull-up, UART1 TX routed out and RX routed in
  gpio_num_t g = (gpio_num_t)pin;
  gpio_reset_pin(g);
  gpio_set_direction(g, GPIO_MODE_INPUT_OUTPUT_OD);
  gpio_set_pull_mode(g, GPIO_PULLUP_ONLY);
  esp_rom_gpio_connect_out_signal(pin, U1TXD_OUT_IDX, false, false);
  esp_rom_gpio_connect_in_signal(pin, U1RXD_IN_IDX, false);
  ready_ = true;
  return true;
}

bool TmcUart::write(uint8_t addr, uint8_t reg, uint32_t val) {
  if (!ready_) return false;
  uint8_t d[8] = {0x05, addr, (uint8_t)(reg | 0x80), (uint8_t)(val >> 24), (uint8_t)(val >> 16),
                  (uint8_t)(val >> 8), (uint8_t)val, 0};
  d[7] = crc(d, 7);
  uart_flush_input(PORT);
  uart_write_bytes(PORT, (const char *)d, 8);
  uart_wait_tx_done(PORT, pdMS_TO_TICKS(10));
  delay(2);
  uart_flush_input(PORT);                                  // drop the echo
  return true;
}

bool TmcUart::read(uint8_t addr, uint8_t reg, uint32_t &val) {
  if (!ready_) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t q[4] = {0x05, addr, reg, 0};
    q[3] = crc(q, 3);
    uart_flush_input(PORT);
    uart_write_bytes(PORT, (const char *)q, 4);
    uart_wait_tx_done(PORT, pdMS_TO_TICKS(10));
    uint8_t b[16];
    int n = uart_read_bytes(PORT, b, 12, pdMS_TO_TICKS(15));   // 4 echo + 8 reply
    for (int i = 0; i + 8 <= n; i++) {
      if (b[i] == 0x05 && b[i + 1] == 0xFF && b[i + 2] == reg && crc(b + i, 7) == b[i + 7]) {
        val = ((uint32_t)b[i + 3] << 24) | ((uint32_t)b[i + 4] << 16) | ((uint32_t)b[i + 5] << 8) | b[i + 6];
        return true;
      }
    }
    delay(2);
  }
  return false;
}
