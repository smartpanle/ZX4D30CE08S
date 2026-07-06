#!/usr/bin/env bash
# 从设备 Flash 读出 coredump 分区到本地文件（需已启用 CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH 且分区表含 coredump）。
# 用法:
#   source $IDF_PATH/export.sh
#   ./scripts/read_coredump_from_flash.sh [串口] [输出文件]
# 示例:
#   ./scripts/read_coredump_from_flash.sh /dev/ttyACM0 ./coredump_raw.bin

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

PORT="${1:-/dev/ttyUSB0}"
OUT="${2:-coredump_raw.bin}"

if [[ -z "${IDF_PATH:-}" ]]; then
  echo "请先执行: source \"\$IDF_PATH/export.sh\"" >&2
  exit 1
fi

PT_OFF="$(grep -E '^CONFIG_PARTITION_TABLE_OFFSET=' sdkconfig 2>/dev/null | cut -d= -f2 || echo 0x9000)"

python "${IDF_PATH}/components/partition_table/parttool.py" \
  --partition-table-file "${ROOT}/partitions.csv" \
  --partition-table-offset "${PT_OFF}" \
  -p "${PORT}" \
  read_partition --partition-name coredump --output "${OUT}"

echo "已写入: ${ROOT}/${OUT}"
echo "解析示例:"
echo "  python \"\${IDF_PATH}/components/espcoredump/espcoredump.py\" info_corefile -t raw -c \"${OUT}\" build/lcd_layer_blending.elf"
