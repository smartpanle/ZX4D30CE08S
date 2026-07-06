# Change Notes (esp_hosted + network check)

## Scope

This document summarizes recent local changes related to `esp_hosted` reset handling and a quick review against the observed runtime issue (panic around HTTP probe stage).

## Files Changed (esp_hosted)

1. `components/esp_hosted/Kconfig`
2. `components/esp_hosted/host/drivers/transport/sdio/sdio_drv.c`
3. `components/esp_hosted/host/drivers/transport/uart/uart_drv.c`
4. `components/esp_hosted/host/drivers/transport/spi_hd/spi_hd_drv.c`
5. `components/esp_hosted/host/drivers/power_save/power_save_drv.c`

## What Was Changed

### 1) Kconfig: allow reset pin `-1`

- `ESP_HOSTED_SDIO_RESET_SLAVE_GPIO_MIN` default updated to allow `-1`.
- `ESP_HOSTED_SDIO_GPIO_RESET_SLAVE` adds default `-1` for `ESP32P4 + P4_DEV_BOARD_NONE`.

Intent:
- Support boards where dedicated reset wiring is not available.

### 2) Transport drivers: skip reset pulse when reset pin is `-1`

- Removed hard asserts requiring reset pin not equal to `-1`.
- Added conditional logic in SDIO/UART/SPI-HD transport:
  - If reset pin is valid, keep reset pulse behavior.
  - If reset pin is `-1`, skip reset and log warning.

Intent:
- Avoid crash/assert when reset line is intentionally not connected.

### 3) Power-save driver: do not fail on reset pin `-1`

- In `hold_slave_reset_gpio_pre_power_save()` and `release_slave_reset_gpio_post_wakeup()`:
  - `-1` now logs warning and returns success instead of error.

Intent:
- Prevent power-save flow from hard failing on no-reset-line boards.

## Review Result vs Current Runtime Symptom

Observed symptom:
- System reaches network connected state.
- HTTP probe succeeds.
- Then Interrupt WDT panic appears.

Findings:
- Recent `esp_hosted` changes do **not** modify HTTP client API usage or lwIP HTTP code path.
- They **do** change reset/recovery behavior of hosted transport.
- With reset pin `-1`, host cannot physically reset slave on link instability; recovery path is weakened.

Practical implication:
- Even if panic appears near HTTP probe timing, root trigger may still be transport-side instability that cannot be recovered due to skipped reset.

## Additional Network File Note

- In `main/network/qmsd_network.c`, `network_http_probe()` is synchronous and currently called in network task.
- Main path SNTP call is commented in one branch, but still exists in OTA branch.
- HTTP probe itself is simple (`esp_http_client_perform()` with timeout), no obvious misuse found in current source.

## Recommended Next Debug Steps

1. Use valid reset GPIO (EN-connected pin) instead of `-1` for A/B check.
2. Temporarily disable host auto-restart-on-comm-failure during debugging to avoid reboot loops.
3. Add precise logs before/after:
   - `network_http_probe()`
   - network task exit
4. Run a control build with HTTP probe skipped, compare stability.

## Conclusion

- The reviewed `esp_hosted` changes are functionally consistent with the requested behavior ("skip reset flow when reset pin is `-1`").
- They are not direct HTTP stack edits.
- They can indirectly increase runtime instability risk by removing hardware reset recovery capability when SDIO/UART/SPI-HD link degrades.

